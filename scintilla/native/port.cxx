// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 Diego Iastrubni <diegoiast@gmail.com>

// Scintilla without a window. The app gives it keys and clicks, and takes back what changed in the
// text and a list of what to draw. Letters stand on a grid of equal cells, as they do in the rest of
// the app, so nothing here has to measure a font.

#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ScintillaTypes.h"
#include "ScintillaMessages.h"
#include "ScintillaStructures.h"
#include "ILoader.h"
#include "ILexer.h"
#include "Scintilla.h"

#include "preprocessor.h"

#include "Debugging.h"
#include "Geometry.h"
#include "Platform.h"
#include "CharacterCategoryMap.h"
#include "Position.h"
#include "UniqueString.h"
#include "SplitVector.h"
#include "Partitioning.h"
#include "RunStyles.h"
#include "ContractionState.h"
#include "CellBuffer.h"
#include "CallTip.h"
#include "KeyMap.h"
#include "Indicator.h"
#include "LineMarker.h"
#include "Style.h"
#include "ViewStyle.h"
#include "CharClassify.h"
#include "Decoration.h"
#include "CaseFolder.h"
#include "Document.h"
#include "CaseConvert.h"
#include "UniConversion.h"
#include "Selection.h"
#include "PositionCache.h"
#include "EditModel.h"
#include "MarginView.h"
#include "EditView.h"
#include "Editor.h"
#include "AutoComplete.h"
#include "ScintillaBase.h"

#include "WordList.h"
#include "LexAccessor.h"
#include "Accessor.h"
#include "LexerModule.h"

using namespace Scintilla;
using namespace Scintilla::Internal;

namespace {

// What the app draws

struct Op {
    // 0 is a rectangle, 1 is a text, 2 is a circle.
    uint32_t kind;
    float x, y, w, h;
    uint32_t color;
    uint32_t from, len;
};

struct Cell {
    double w = 8;
    double h = 16;
};

int decode(std::string_view s, size_t at, int &len) {
    const auto b = [&](size_t i) { return static_cast<unsigned char>(at + i < s.size() ? s[at + i] : 0); };
    const unsigned c = b(0);
    if (c < 0x80) {
        len = 1;
        return static_cast<int>(c);
    }
    if (c >= 0xF0) {
        len = 4;
        return static_cast<int>((c & 7) << 18 | (b(1) & 63) << 12 | (b(2) & 63) << 6 | (b(3) & 63));
    }
    if (c >= 0xE0) {
        len = 3;
        return static_cast<int>((c & 15) << 12 | (b(1) & 63) << 6 | (b(2) & 63));
    }
    len = c >= 0xC0 ? 2 : 1;
    return static_cast<int>((c & 31) << 6 | (b(1) & 63));
}

// How many cells a letter takes.
int cells(int c) {
    if (c < 0x300) {
        return 1;
    }
    const auto category = CategoriseCharacter(c);
    if (category == ccMn || category == ccMe || category == ccCf) {
        return 0;
    }
    const bool wide = (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0x303E) || (c >= 0x3041 && c <= 0xA4CF) ||
                      (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) ||
                      (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) ||
                      (c >= 0x1F680 && c <= 0x1F6FF) || (c >= 0x1F900 && c <= 0x1F9FF) || (c >= 0x20000 && c <= 0x3FFFD);
    return wide ? 2 : 1;
}

class GridFont : public Font {};

// The window and every surface point at this.
struct Canvas {
    Cell cell;
    PRectangle client;
    std::vector<Op> ops;
    std::string text;
    bool dirty = true;
};

class GridSurface : public Surface {
    Canvas *canvas;
    // A small picture that is only a pattern keeps its first colour.
    bool drawing = false;
    std::optional<ColourRGBA> pattern;
    std::vector<PRectangle> clips;

    PRectangle Clip() const { return clips.empty() ? canvas->client : clips.back(); }

    void Rect(PRectangle rc, ColourRGBA colour) {
        if (!drawing) {
            if (!pattern) {
                pattern = colour;
            }
            return;
        }
        const PRectangle c = Clip();
        const double x = std::max(rc.left, c.left);
        const double y = std::max(rc.top, c.top);
        const double w = std::min(rc.right, c.right) - x;
        const double h = std::min(rc.bottom, c.bottom) - y;
        if (w <= 0 || h <= 0 || colour.GetAlpha() == 0) {
            return;
        }
        canvas->ops.push_back({0, static_cast<float>(x), static_cast<float>(y), static_cast<float>(w),
                               static_cast<float>(h), static_cast<uint32_t>(colour.AsInteger()), 0, 0});
    }

    void Frame(PRectangle rc, ColourRGBA colour) {
        Rect(PRectangle(rc.left, rc.top, rc.right, rc.top + 1), colour);
        Rect(PRectangle(rc.left, rc.bottom - 1, rc.right, rc.bottom), colour);
        Rect(PRectangle(rc.left, rc.top + 1, rc.left + 1, rc.bottom - 1), colour);
        Rect(PRectangle(rc.right - 1, rc.top + 1, rc.right, rc.bottom - 1), colour);
    }

    void Piece(double x, double y, double w, std::string_view piece, uint32_t colour) {
        // Goes on where the last one ended, so a line is few pieces and not many.
        if (!canvas->ops.empty()) {
            Op &last = canvas->ops.back();
            const auto ascii = [](std::string_view s) {
                return std::all_of(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 128; });
            };
            if (last.kind == 1 && last.color == colour && last.y == static_cast<float>(y) &&
                std::fabs(last.x + last.w - x) < 0.01 && ascii(piece) &&
                ascii(std::string_view(canvas->text).substr(last.from))) {
                canvas->text += piece;
                last.w += static_cast<float>(w);
                last.len += static_cast<uint32_t>(piece.size());
                return;
            }
        }
        canvas->ops.push_back({1, static_cast<float>(x), static_cast<float>(y), static_cast<float>(w),
                               static_cast<float>(canvas->cell.h), colour, static_cast<uint32_t>(canvas->text.size()),
                               static_cast<uint32_t>(piece.size())});
        canvas->text += piece;
    }

    void Write(PRectangle rc, XYPOSITION ybase, std::string_view text, ColourRGBA fore) {
        if (!drawing) {
            return;
        }
        const PRectangle clip = Clip();
        const double unit = canvas->cell.w;
        const double y = ybase - Ascent(nullptr);
        const auto colour = static_cast<uint32_t>(fore.AsInteger());
        double x = rc.left;
        size_t i = 0;
        while (i < text.size() && x < clip.right) {
            // Letters outside ASCII are drawn together, so the font can join and turn them, and
            // apart from the others, so a wrong width moves nothing else.
            const bool plain = static_cast<unsigned char>(text[i]) < 128;
            size_t start = i;
            double from = x;
            while (i < text.size() && (static_cast<unsigned char>(text[i]) < 128) == plain) {
                int len = 1;
                const double w = plain ? unit : unit * cells(decode(text, i, len));
                // A letter that is mostly outside is left out.
                if (x + w / 2 < clip.left) {
                    start = i + len;
                    from = x + w;
                }
                x += w;
                i += len;
                if (x >= clip.right) {
                    break;
                }
            }
            i = std::min(i, text.size());
            if (start < i) {
                const std::string_view piece = text.substr(start, i - start);
                if (piece.find_first_not_of(' ') != std::string_view::npos) {
                    Piece(from, y, x - from, piece, colour);
                }
            }
        }
    }

public:
    explicit GridSurface(Canvas *canvas_ = nullptr) : canvas(canvas_) {}

    void Init(WindowID wid) override { canvas = static_cast<Canvas *>(wid); }
    void Init(SurfaceID, WindowID wid) override {
        canvas = static_cast<Canvas *>(wid);
        drawing = true;
    }
    std::unique_ptr<Surface> AllocatePixMap(int, int) override { return std::make_unique<GridSurface>(canvas); }
    void SetMode(SurfaceMode) override {}
    void Release() noexcept override {}
    int SupportsFeature(Supports) noexcept override { return 0; }
    bool Initialised() override { return canvas != nullptr; }
    int LogPixelsY() override { return 72; }
    int PixelDivisions() override { return 1; }
    int DeviceHeightFont(int points) override { return points; }

    void LineDraw(Point a, Point b, Stroke stroke) override {
        if (a.x == b.x || a.y == b.y) {
            Rect(PRectangle(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x) + 1, std::max(a.y, b.y) + 1),
                 stroke.colour);
            return;
        }
        // The head of the arrow of a tab is slanted. Its end belongs to the line that goes on from there.
        const int steps = static_cast<int>(std::lround(std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y))));
        for (int i = 0; i < steps; i++) {
            const double x = a.x + (b.x - a.x) * i / steps, y = a.y + (b.y - a.y) * i / steps;
            Rect(PRectangle(x, y, x + 1, y + 1), stroke.colour);
        }
    }
    void PolyLine(const Point *pts, size_t npts, Stroke stroke) override {
        for (size_t i = 1; i < npts; i++) {
            LineDraw(pts[i - 1], pts[i], stroke);
        }
    }
    void Polygon(const Point *, size_t, FillStroke) override {}
    void RectangleDraw(PRectangle rc, FillStroke fs) override {
        Rect(rc, fs.fill.colour);
        Frame(rc, fs.stroke.colour);
    }
    void RectangleFrame(PRectangle rc, Stroke stroke) override { Frame(rc, stroke.colour); }
    void FillRectangle(PRectangle rc, Fill fill) override { Rect(rc, fill.colour); }
    void FillRectangleAligned(PRectangle rc, Fill fill) override { Rect(rc, fill.colour); }
    void FillRectangle(PRectangle rc, Surface &other) override {
        const auto &p = static_cast<GridSurface &>(other);
        if (p.pattern) {
            Rect(rc, *p.pattern);
        }
    }
    void RoundedRectangle(PRectangle rc, FillStroke fs) override { RectangleDraw(rc, fs); }
    void AlphaRectangle(PRectangle rc, XYPOSITION, FillStroke fs) override { RectangleDraw(rc, fs); }
    void GradientRectangle(PRectangle rc, const std::vector<ColourStop> &stops, GradientOptions) override {
        if (!stops.empty()) {
            Rect(rc, stops.front().colour);
        }
    }
    void DrawRGBAImage(PRectangle, int, int, const unsigned char *) override {}
    void Ellipse(PRectangle rc, FillStroke fs) override {
        canvas->ops.push_back({2, static_cast<float>(rc.left), static_cast<float>(rc.top), static_cast<float>(rc.Width()),
                               static_cast<float>(rc.Height()), static_cast<uint32_t>(fs.fill.colour.AsInteger()), 0, 0});
    }
    void Stadium(PRectangle rc, FillStroke fs, Ends) override { RectangleDraw(rc, fs); }
    void Copy(PRectangle rc, Point, Surface &other) override { FillRectangle(rc, other); }

    // Only for text from right to left as a whole, which is not turned on.
    std::unique_ptr<IScreenLineLayout> Layout(const IScreenLine *) override { return {}; }

    void DrawTextNoClip(PRectangle rc, const Font *, XYPOSITION ybase, std::string_view text, ColourRGBA fore,
                        ColourRGBA back) override {
        Rect(rc, back);
        Write(rc, ybase, text, fore);
    }
    void DrawTextClipped(PRectangle rc, const Font *font, XYPOSITION ybase, std::string_view text, ColourRGBA fore,
                         ColourRGBA back) override {
        DrawTextNoClip(rc, font, ybase, text, fore, back);
    }
    void DrawTextTransparent(PRectangle rc, const Font *, XYPOSITION ybase, std::string_view text,
                             ColourRGBA fore) override {
        Write(rc, ybase, text, fore);
    }
    void MeasureWidths(const Font *, std::string_view text, XYPOSITION *positions) override {
        double x = 0;
        for (size_t i = 0; i < text.size();) {
            int len = 1;
            x += canvas->cell.w * cells(decode(text, i, len));
            for (int k = 0; k < len && i < text.size(); k++) {
                positions[i++] = x;
            }
        }
    }
    XYPOSITION WidthText(const Font *, std::string_view text) override {
        double x = 0;
        for (size_t i = 0; i < text.size();) {
            int len = 1;
            x += canvas->cell.w * cells(decode(text, i, len));
            i += len;
        }
        return x;
    }
    void DrawTextNoClipUTF8(PRectangle rc, const Font *f, XYPOSITION y, std::string_view t, ColourRGBA fore,
                            ColourRGBA back) override {
        DrawTextNoClip(rc, f, y, t, fore, back);
    }
    void DrawTextClippedUTF8(PRectangle rc, const Font *f, XYPOSITION y, std::string_view t, ColourRGBA fore,
                             ColourRGBA back) override {
        DrawTextNoClip(rc, f, y, t, fore, back);
    }
    void DrawTextTransparentUTF8(PRectangle rc, const Font *f, XYPOSITION y, std::string_view t,
                                 ColourRGBA fore) override {
        DrawTextTransparent(rc, f, y, t, fore);
    }
    void MeasureWidthsUTF8(const Font *f, std::string_view t, XYPOSITION *p) override { MeasureWidths(f, t, p); }
    XYPOSITION WidthTextUTF8(const Font *f, std::string_view t) override { return WidthText(f, t); }

    XYPOSITION Ascent(const Font *) override { return std::round(canvas->cell.h * 0.8); }
    XYPOSITION Descent(const Font *f) override { return canvas->cell.h - Ascent(f); }
    XYPOSITION InternalLeading(const Font *) override { return 0; }
    XYPOSITION Height(const Font *) override { return canvas->cell.h; }
    XYPOSITION AverageCharWidth(const Font *) override { return canvas->cell.w; }

    void SetClip(PRectangle rc) override {
        const PRectangle c = Clip();
        clips.push_back(PRectangle(std::max(rc.left, c.left), std::max(rc.top, c.top), std::min(rc.right, c.right),
                                   std::min(rc.bottom, c.bottom)));
    }
    void PopClip() override {
        if (!clips.empty()) {
            clips.pop_back();
        }
    }
    void FlushCachedState() override {}
    void FlushDrawing() override {}
};

// The app draws its own lists, so this one only has to be there.
class NoList : public ListBox {
public:
    void SetFont(const Font *) override {}
    void Create(Window &, int, Point, int, bool, Technology) override {}
    void SetAverageCharWidth(int) override {}
    void SetVisibleRows(int) override {}
    int GetVisibleRows() const override { return 0; }
    PRectangle GetDesiredRect() override { return PRectangle(); }
    int CaretFromEdge() override { return 0; }
    void Clear() noexcept override {}
    void Append(char *, int) override {}
    int Length() override { return 0; }
    void Select(int) override {}
    int GetSelection() override { return -1; }
    int Find(const char *) override { return -1; }
    std::string GetValue(int) override { return {}; }
    void RegisterImage(int, const char *) override {}
    void RegisterRGBAImage(int, int, int, const unsigned char *) override {}
    void ClearRegisteredImages() override {}
    void SetDelegate(IListBoxDelegate *) override {}
    void SetList(const char *, char, char) override {}
    void SetOptions(ListOptions) override {}
};

}

// What Scintilla asks its platform for. A window is a Canvas.
namespace Scintilla::Internal {

std::shared_ptr<Font> Font::Allocate(const FontParameters &) { return std::make_shared<GridFont>(); }
std::unique_ptr<Surface> Surface::Allocate(Technology) { return std::make_unique<GridSurface>(); }

Window::~Window() noexcept = default;
void Window::Destroy() noexcept { wid = nullptr; }
PRectangle Window::GetPosition() const { return wid ? static_cast<Canvas *>(wid)->client : PRectangle(); }
void Window::SetPosition(PRectangle) {}
void Window::SetPositionRelative(PRectangle, const Window *) {}
PRectangle Window::GetClientPosition() const { return GetPosition(); }
void Window::Show(bool) {}
void Window::InvalidateAll() {
    if (wid) {
        static_cast<Canvas *>(wid)->dirty = true;
    }
}
void Window::InvalidateRectangle(PRectangle) { InvalidateAll(); }
void Window::SetCursor(Cursor) {}
PRectangle Window::GetMonitorRect(Point) { return GetPosition(); }

ListBox::ListBox() noexcept = default;
ListBox::~ListBox() noexcept = default;
std::unique_ptr<ListBox> ListBox::Allocate() { return std::make_unique<NoList>(); }

Menu::Menu() noexcept : mid(nullptr) {}
void Menu::CreatePopUp() {}
void Menu::Destroy() noexcept {}
void Menu::Show(Point, const Window &) {}

namespace Platform {
ColourRGBA Chrome() { return ColourRGBA(0x80, 0x80, 0x80); }
ColourRGBA ChromeHighlight() { return ColourRGBA(0xC0, 0xC0, 0xC0); }
const char *DefaultFont() { return "mono"; }
int DefaultFontSize() { return 10; }
unsigned int DoubleClickTime() { return 500; }
void DebugDisplay(const char *) noexcept {}
void DebugPrintf(const char *, ...) noexcept {}
bool ShowAssertionPopUps(bool) noexcept { return false; }
void Assert(const char *, const char *, int) noexcept {}
}

}

// All of Lexilla. Its own list makes a lexer by its name too, but does not tell what the styles are for.
extern const Lexilla::LexerModule lmAsm, lmBash, lmBatch, lmCPP, lmCss, lmCmake, lmDart, lmDiff, lmHTML, lmXML, lmJSON,
    lmLua, lmMake, lmMarkdown, lmPascal, lmPerl, lmPowerShell, lmProps, lmPython, lmRuby, lmRust, lmSQL, lmTOML, lmYAML,
    lmZig;
extern const Lexilla::LexerModule lmA68k, lmAbaqus, lmAda, lmAPDL, lmAs, lmAsciidoc, lmAsn1, lmASY, lmAU3, lmAVE,
    lmAVS, lmBaan, lmBibTeX, lmBlitzBasic, lmBullant, lmCaml, lmCIL, lmClw, lmClwNoCase, lmCOBOL, lmCoffeeScript,
    lmConf, lmCPPNoCase, lmCsound, lmD, lmDataflex, lmDMAP, lmDMIS, lmECL, lmEDIFACT, lmEiffel, lmEiffelkw,
    lmErlang, lmErrorList, lmESCRIPT, lmEscSeq, lmF77, lmFlagShip, lmForth, lmFortran, lmFreeBasic, lmFSharp, lmGAP,
    lmGDScript, lmGui4Cli, lmHaskell, lmHollywood, lmIHex, lmIndent, lmInno, lmJulia, lmKix, lmKVIrc, lmLatex,
    lmLISP, lmLiterateHaskell, lmLot, lmLout, lmMagikSF, lmMatlab, lmMaxima, lmMETAPOST, lmMMIXAL, lmModula,
    lmMSSQL, lmMySQL, lmNim, lmNimrod, lmNix, lmNncrontab, lmNsis, lmOctave, lmOpal, lmOScript, lmPB, lmPHPSCRIPT,
    lmPLM, lmPO, lmPOV, lmPowerPro, lmProgress, lmPS, lmPureBasic, lmR, lmRaku, lmREBOL, lmRegistry, lmSAS,
    lmScriptol, lmSINEX, lmSmalltalk, lmSML, lmSorc, lmSpecman, lmSpice, lmSrec, lmStata, lmSTTXT, lmTACL, lmTADS3,
    lmTAL, lmTCL, lmTCMD, lmTEHex, lmTeX, lmTroff, lmTxt2tags, lmVB, lmVBScript, lmVerilog, lmVHDL, lmVisualProlog,
    lmX12;
// Our own, in blood.cxx.
extern const Lexilla::LexerModule lmBlood;

namespace {

struct Language {
    const char *name;
    const Lexilla::LexerModule *module;
    // One letter for each style, for a lexer that does not describe its styles well.
    const char *styles = nullptr;
};

// The letters: c comment, k keyword, s string, n number, p preprocessor, t type or name, o operator,
// e error, h heading, a added, r removed, d dim, and a dot for the rest.
const Language languages[] = {
    {"asm", &lmAsm},
    {"bash", &lmBash},
    {"batch", &lmBatch},
    {"blood", &lmBlood, ".ccnspsktpo."},
    {"cpp", &lmCPP},
    {"css", &lmCss, ".ktppop..ctkkssppppppp" "kn"},
    {"cmake", &lmCmake, ".csssk.ptkkkkpn"},
    {"dart", &lmDart},
    {"diff", &lmDiff, ".cchpratarar"},
    {"html", &lmHTML},
    {"xml", &lmXML},
    {"json", &lmJSON, ".nsetsccosskke"},
    {"lua", &lmLua},
    {"make", &lmMake, ".cp.ot...e"},
    {"markdown", &lmMarkdown, "..kkpphhhhhh.ppcddtsssddt"},
    {"pascal", &lmPascal},
    {"perl", &lmPerl},
    {"powershell", &lmPowerShell, ".cssnpo.kttttcssc"},
    {"props", &lmProps, ".ckost"},
    {"python", &lmPython},
    {"ruby", &lmRuby},
    {"rust", &lmRust},
    {"sql", &lmSQL, ".cccnkssppo..c.ctcettttso"},
    {"toml", &lmTOML, ".c.knkteosssspne"},
    {"yaml", &lmYAML, ".ckknto.eo"},
    {"zig", &lmZig},
    // Those that are seldom needed.
    {"a68k", &lmA68k, ".cnnnsokktppts.pccc"},
    {"abaqus", &lmAbaqus, ".ccnsoktkkkpt"},
    {"abl", &lmProgress, ".nksspo.kkc.cpp"},
    {"ada", &lmAda, ".k.nosesetce"},
    {"apdl", &lmAPDL, ".ccnsoktkkkpt"},
    {"as", &lmAs},
    {"asciidoc", &lmAsciidoc, ".kkpphhhhhhppctsdccsspsp"},
    {"asn1", &lmAsn1, ".c.sntkptto"},
    {"asy", &lmASY, ".ccnksso.ect"},
    {"au3", &lmAU3, ".ccntkpsottppptt"},
    {"ave", &lmAVE, ".cnk..sne.okttttt"},
    {"avs", &lmAVS, ".cccno.sskttttt"},
    {"baan", &lmBaan, ".ccnkspo.ettttttttttttttt"},
    {"bib", &lmBibTeX, ".kttpsc"},
    {"blitzbasic", &lmBlitzBasic, ".cnkspo.netttnptenncccc"},
    {"bullant", &lmBullant, ".cccnkss.po.essctcctsssccs.p"},
    {"caml", &lmCaml, "..tkttpons.scccc"},
    {"cil", &lmCIL},
    {"clarion", &lmClw, ".tcs.nnskppttpnee"},
    {"clarionnocase", &lmClwNoCase, ".tcs.nnskppttpnee"},
    {"COBOL", &lmCOBOL, ".cccnksstpo.....t"},
    {"coffeescript", &lmCoffeeScript, ".cccnkss.po.essctcctsscsct"},
    {"conf", &lmConf, ".cn.tpsonk"},
    {"cppnocase", &lmCPPNoCase},
    {"csound", &lmCsound, ".cnok.khtcttttte"},
    {"d", &lmD, ".ccccnktttseso.cccssttt"},
    {"dataflex", &lmDataflex, "..pscppnnksekop"},
    {"DMAP", &lmDMAP, ".cnsseo.ktt"},
    {"DMIS", &lmDMIS, ".csnkktddt"},
    {"ecl", &lmECL, ".ccnskos.p..essckccttttcarpp"},
    {"edifact", &lmEDIFACT, ".koooopke"},
    {"eiffel", &lmEiffel, ".cnksso.e"},
    {"eiffelkw", &lmEiffelkw, ".cnksso.e"},
    {"erlang", &lmErlang, ".ctnkso.tsppptccccsssstpp......e"},
    {"errorlist", &lmErrorList},
    {"escript", &lmESCRIPT, ".cccnkso.ott"},
    {"escseq", &lmEscSeq},
    {"f77", &lmF77, ".cnsseo.kttpot"},
    {"fcST", &lmSTTXT, ".ccktttnnpossse.ntp"},
    {"flagship", &lmFlagShip, ".ccccccktttnspo.nenod.ccttnspo.e"},
    {"forth", &lmForth, ".cc.kkkktnst"},
    {"fortran", &lmFortran, ".cnsseo.kttpot"},
    {"freebasic", &lmFreeBasic, ".cnkspo.netttnptenncccc"},
    {"fsharp", &lmFSharp, ".ktttt..ccpnonsss.p"},
    {"gap", &lmGAP, "..ktttssocne"},
    {"gdscript", &lmGDScript},
    {"gui4cli", &lmGui4Cli, ".ccttpkkso"},
    {"haskell", &lmHaskell, "..knssttttpotccccppeoco"},
    {"hollywood", &lmHollywood, ".ccnktttsspo.nn"},
    {"ihex", &lmIHex, ".kpenennnnnn.t..nee"},
    {"indent", &lmIndent},
    {"inno", &lmInno, ".ckphppcttss"},
    {"julia", &lmJulia},
    {"kix", &lmKix, ".cssntpktoc"},
    {"kvirc", &lmKVIrc, ".ccskkkttnoss"},
    {"latex", &lmLatex, ".kpscpscskppe"},
    {"lisp", &lmLISP, ".cnktts.e.opc"},
    {"literatehaskell", &lmLiterateHaskell, "..knssttttpotccccppeoco"},
    {"lot", &lmLot, ".hdpaee"},
    {"lout", &lmLout, ".cnktttso.e"},
    {"magiksf", &lmMagikSF, ".cssn.okkoooekptc"},
    {"matlab", &lmMatlab, ".cknkso.s"},
    {"maxima", &lmMaxima, "oocnsk"},
    {"metapost", &lmMETAPOST, ".pook.t"},
    {"mmixal", &lmMMIXAL, ".ctk.ke..ntsstnopp"},
    {"modula", &lmModula, ".ccckknnnsssstppoe"},
    {"mssql", &lmMSSQL, ".ccnso.t.ktttttt"},
    {"mysql", &lmMySQL, ".cctttnkktksssot.stttk"},
    {"nim", &lmNim},
    {"nimrod", &lmNimrod, ".cnssksstto.cetpssssp"},
    {"nix", &lmNix},
    {"nncrontab", &lmNncrontab, ".ckhkponsp"},
    {"nsis", &lmNsis, ".csssttttkkkpsnkkkc"},
    {"octave", &lmOctave, ".cknkso.s"},
    {"opal", &lmOpal, ".ccnktson"},
    {"oscript", &lmOScript, ".cccpnssn.tkotttttt"},
    {"phpscript", &lmPHPSCRIPT},
    {"PL/M", &lmPLM, ".csn.okk"},
    {"po", &lmPO, ".cksksksecc.ssse"},
    {"pov", &lmPOV, ".ccno.sepettttttt"},
    {"powerbasic", &lmPB, ".cnkspo.netttnptenncccc"},
    {"powerpro", &lmPowerPro, ".ccnktttss.o.esst"},
    {"ps", &lmPS, ".cccn.ktpooossse"},
    {"purebasic", &lmPureBasic, ".cnkspo.netttnptenncccc"},
    {"r", &lmR},
    {"raku", &lmRaku, ".ecccsssssssssstnpokt.ttttttt"},
    {"rebol", &lmREBOL, ".ccposssnnnnnnssssnn.kttttttt"},
    {"registry", &lmRegistry, ".ctsntheppppo"},
    {"sas", &lmSAS, ".cccno.stkpppkpk"},
    {"scriptol", &lmScriptol, "..ccccnsseko.stp"},
    {"sinex", &lmSINEX, ".ckknn"},
    {"smalltalk", &lmSmalltalk, ".sncponkkntkotosk"},
    {"SML", &lmSML, "..tkttpons.scccc"},
    {"sorcins", &lmSorc, ".kpcse.onn"},
    {"specman", &lmSpecman, "c.ccnksttpo.est....t"},
    {"spice", &lmSpice, "..kttnonc"},
    {"srec", &lmSrec, ".kpenennnnnn.t..nee"},
    {"stata", &lmStata, ".cccno.stkpp"},
    {"TACL", &lmTACL, ".cccnksskpo.essctcctsssccs.p"},
    {"tads3", &lmTADS3, "..pccokn.sssppt.sttto"},
    {"TAL", &lmTAL, ".cccnksskpo.essctcctsssccs.p"},
    {"tcl", &lmTCL, ".ccnsso.ttppktttttttcc"},
    {"tcmd", &lmTCMD, ".cktdk.otpt"},
    {"tehex", &lmTEHex, ".kpenennnnnn.t..nee"},
    {"tex", &lmTeX, ".pook"},
    {"troff", &lmTroff, ".kknosc.sppnpppppoppppdppppp"},
    {"txt2tags", &lmTxt2tags, "..kkpphhhhhh.ppcddtssscppp"},
    {"vb", &lmVB},
    {"vbscript", &lmVBScript},
    {"verilog", &lmVerilog, ".cccnksttpo.e......tctttt"},
    {"vhdl", &lmVHDL, ".ccnso.ekopttttc"},
    {"visualprolog", &lmVisualProlog},
    {"x12", &lmX12, ".ehpthooo"},
};

char letter_of(const Language &l, ILexer5 *lexer, int style) {
    if (l.styles) {
        return style < static_cast<int>(std::strlen(l.styles)) ? l.styles[style] : '.';
    }
    if (style >= lexer->NamedStyles()) {
        return '.';
    }
    const std::string_view tags = lexer->TagsOfStyle(style);
    const std::string_view name = lexer->NameOfStyle(style);
    const auto has = [](std::string_view s, std::string_view part) { return s.find(part) != std::string_view::npos; };
    if (has(tags, "error")) {
        return 'e';
    }
    if (has(tags, "comment")) {
        return 'c';
    }
    if (has(tags, "keyword") || has(tags, "tag")) {
        return 'k';
    }
    if (has(tags, "numeric") || has(tags, "number")) {
        return 'n';
    }
    if (has(tags, "literal")) {
        return 's';
    }
    if (has(tags, "preprocessor") || has(tags, "attribute") || has(tags, "annotation")) {
        return 'p';
    }
    if (has(tags, "operator")) {
        return 'o';
    }
    // Further lists of words, and names where they are defined.
    for (const char *part : {"WORD", "KW_", "CLASS", "DEFNAME", "FUNCTION", "MODULE", "LABEL", "SCALAR"}) {
        if (has(name, part)) {
            return 't';
        }
    }
    return '.';
}

enum Colour { Text, Base, Dim, Line, Select, Accent, Space, Comment, Keyword, String, Number, Pre, Type, Error, Heading, Added, Removed, Changed, Same, Guide, AddedLine, RemovedLine, HeadingLine, COLOURS };

struct Change {
    uint64_t from_line, from_col, to_line, to_col, len;
};

struct State {
    uint64_t anchor_line, anchor_col, caret_line, caret_col;
    // In rows on the screen: folded lines have none, and wrapped lines have more than one.
    uint64_t first, rows;
    double left, gutter;
    // 1 when there is something to undo, and 2 more to redo.
    uint64_t steps;
    double caret_x, caret_y;
    uint64_t cursors;
};

// More than this in one go, and the app takes the whole text instead.
constexpr size_t MOST_CHANGES = 64;

constexpr int PROBLEMS_MARGIN = 0;
constexpr int LINES_MARGIN = 1;
constexpr int CHANGES_MARGIN = 2;
constexpr int FOLD_MARGIN = 3;
// Errors, warnings and notes, in this order. A mark with a higher number covers the others of its line.
constexpr int PROBLEMS = 3;
constexpr int problem_mark(int kind) { return PROBLEMS - 1 - kind; }
// What draws behind a whole line, in the order of the colours from `AddedLine` on.
constexpr int LINE_MARK = PROBLEMS;
constexpr int LINE_MARKS = 3;
// The first indicator that no lexer uses.
constexpr int SAME_WORD = INDICATOR_CONTAINER;
constexpr int PROBLEM_LINE = SAME_WORD + 1;
// Shorter words, as "i" and "if", are everywhere and get no marks.
constexpr Sci::Position LEAST_LETTERS = 3;
// Each cursor has to move with every letter, so a very common word in a large text does not get one everywhere.
constexpr size_t MOST_CURSORS = 2000;

class Port : public ScintillaBase {
    Canvas canvas;
    bool captured = false;
    // The app's own edits are not told back to it.
    bool quiet = false;
    bool indenting = false;
    unsigned int clock = 100000;
    // In milliseconds, and zero while the caret does not blink.
    int blink = 0;
    uint64_t blink_at = 0;
    const Language *language = nullptr;
    // What each style is, see `letter_of`. The lexer belongs to the document, which another editor may share.
    std::array<char, STYLE_MAX + 1> letters{};
    std::array<ColourRGBA, COLOURS> colours{};
    std::vector<std::pair<Change, std::string>> changes;
    bool too_many = false;

public:
    Port() {
        wMain = &canvas;
        Send(Message::SetCodePage, CpUtf8);
        Send(Message::SetBufferedDraw, 0);
        Send(Message::SetEOLMode, SC_EOL_LF);
        Send(Message::SetPasteConvertEndings, 1);
        // As `ui.FieldBlink`, which the other texts of the app blink with.
        Send(Message::SetCaretPeriod, 530);
        Send(Message::SetHScrollBar, 0);
        Send(Message::SetVScrollBar, 0);
        Send(Message::SetEndAtLastLine, 1);
        Send(Message::SetUseTabs, 0);
        Send(Message::SetTabIndents, 1);
        // The dot of a space. One of 1 is hardly seen.
        Send(Message::SetWhitespaceSize, 2);
        Send(Message::SetMarginLeft, 0, 6);
        Send(Message::SetMargins, FOLD_MARGIN + 1);
        Send(Message::SetMarginTypeN, PROBLEMS_MARGIN, SC_MARGIN_SYMBOL);
        Send(Message::SetMarginMaskN, PROBLEMS_MARGIN, (1 << PROBLEMS) - 1);
        Send(Message::SetMarginWidthN, PROBLEMS_MARGIN, 0);
        Send(Message::SetMarginTypeN, LINES_MARGIN, SC_MARGIN_NUMBER);
        // What draws behind a line has to be in the mask of a margin. This one shows only numbers.
        Send(Message::SetMarginMaskN, LINES_MARGIN, ((1 << LINE_MARKS) - 1) << LINE_MARK);
        Send(Message::SetMarginTypeN, CHANGES_MARGIN, SC_MARGIN_SYMBOL);
        Send(Message::SetMarginMaskN, CHANGES_MARGIN, SC_MASK_HISTORY);
        Send(Message::SetMarginTypeN, FOLD_MARGIN, SC_MARGIN_SYMBOL);
        Send(Message::SetMarginMaskN, FOLD_MARGIN, SC_MASK_FOLDERS);
        Send(Message::SetMarginSensitiveN, FOLD_MARGIN, 1);
        Send(Message::SetMarginWidthN, CHANGES_MARGIN, 0);
        // A line that is the same as on the disk has no mark, also when it was changed and then saved.
        for (int m = SC_MARKNUM_HISTORY_REVERTED_TO_ORIGIN; m <= SC_MARKNUM_HISTORY_REVERTED_TO_MODIFIED; m++) {
            Send(Message::MarkerDefine, m, m == SC_MARKNUM_HISTORY_SAVED ? SC_MARK_EMPTY : SC_MARK_FULLRECT);
        }
        Send(Message::SetAutomaticFold, SC_AUTOMATICFOLD_SHOW | SC_AUTOMATICFOLD_CLICK | SC_AUTOMATICFOLD_CHANGE);
        const std::pair<int, int> marks[] = {
            {SC_MARKNUM_FOLDER, SC_MARK_BOXPLUS},        {SC_MARKNUM_FOLDEROPEN, SC_MARK_BOXMINUS},
            {SC_MARKNUM_FOLDEREND, SC_MARK_BOXPLUS},     {SC_MARKNUM_FOLDEROPENMID, SC_MARK_BOXMINUS},
            {SC_MARKNUM_FOLDERSUB, SC_MARK_EMPTY},       {SC_MARKNUM_FOLDERTAIL, SC_MARK_EMPTY},
            {SC_MARKNUM_FOLDERMIDTAIL, SC_MARK_EMPTY},
        };
        for (const auto &m : marks) {
            Send(Message::MarkerDefine, m.first, m.second);
        }
        for (int kind = 0; kind < PROBLEMS; kind++) {
            Send(Message::MarkerDefine, problem_mark(kind), SC_MARK_CIRCLE);
            Send(Message::IndicSetStyle, PROBLEM_LINE + kind, INDIC_SQUIGGLE);
        }
        for (int m = LINE_MARK; m < LINE_MARK + LINE_MARKS; m++) {
            Send(Message::MarkerDefine, m, SC_MARK_BACKGROUND);
        }
        Send(Message::IndicSetStyle, SAME_WORD, INDIC_STRAIGHTBOX);
        Send(Message::IndicSetUnder, SAME_WORD, 1);
        Send(Message::SetMultipleSelection, 1);
        Send(Message::SetAdditionalSelectionTyping, 1);
        // Undo brings the cursors back too.
        Send(Message::SetUndoSelectionHistory, SC_UNDO_SELECTION_HISTORY_ENABLED);
        // The app draws nothing behind a drag of text.
        dragDropEnabled = false;
    }
    ~Port() override { Finalise(); }

    sptr_t Send(Message m, uptr_t w = 0, sptr_t l = 0) { return WndProc(m, w, l); }
    sptr_t SendText(Message m, uptr_t w, const std::string &s) { return WndProc(m, w, reinterpret_cast<sptr_t>(s.c_str())); }

    // The parts of a window

    void Initialise() override {}
    // Scintilla has other timers too, but the app scrolls by itself.
    void FineTickerStart(TickReason reason, int millis, int) override {
        if (reason == TickReason::caret) {
            blink = millis;
            blink_at = 0;
        }
    }
    void FineTickerCancel(TickReason reason) override {
        if (reason == TickReason::caret) {
            blink = 0;
        }
    }
    // Shows or hides the caret when it is time. Returns when to call again, in nanoseconds, or 0 for never.
    uint64_t Blink(uint64_t now) {
        if (blink == 0) {
            return 0;
        }
        if (blink_at != 0 && now < blink_at) {
            return blink_at;
        }
        if (blink_at != 0) {
            TickFor(TickReason::caret);
        }
        blink_at = now + static_cast<uint64_t>(blink) * 1000000;
        return blink_at;
    }
    PRectangle GetClientRectangle() const override { return canvas.client; }
    void SetHorizontalScrollPos() override {}
    bool ModifyScrollBars(Sci::Line, Sci::Line) override { return false; }
    // The clipboard belongs to the app.
    void Copy() override {}
    void Paste() override {}
    void ClaimSelection() override {}
    void NotifyChange() override {}
    void CopyToClipboard(const SelectionText &) override {}
    void SetMouseCapture(bool on) override { captured = on; }
    bool HaveMouseCapture() override { return captured; }
    std::string UTF8FromEncoded(std::string_view s) const override { return std::string(s); }
    std::string EncodedFromUTF8(std::string_view s) const override { return std::string(s); }
    sptr_t DefWndProc(Message, uptr_t, sptr_t) override { return 0; }
    void CreateCallTipWindow(PRectangle) override {}
    void AddToPopUp(const char *, int, bool) override {}
    void ScrollText(Sci::Line) override { canvas.dirty = true; }
    std::string CaseMapString(const std::string &s, CaseMapping mapping) override {
        if (mapping == CaseMapping::same) {
            return s;
        }
        return CaseConvertString(s, mapping == CaseMapping::upper ? CaseConversion::upper : CaseConversion::lower);
    }

    // What the app is told

    std::pair<uint64_t, uint64_t> Place(Sci::Position at) {
        const auto line = pdoc->SciLineFromPosition(at);
        return {static_cast<uint64_t>(line), static_cast<uint64_t>(at - pdoc->LineStart(line))};
    }

    Sci::Position Offset(uint64_t line, uint64_t col) {
        const auto l = std::min<Sci::Line>(static_cast<Sci::Line>(line), pdoc->LinesTotal() - 1);
        return std::min<Sci::Position>(pdoc->LineStart(l) + static_cast<Sci::Position>(col), pdoc->LineEnd(l));
    }

    void Note(Sci::Position from, Sci::Position to, std::string text) {
        if (quiet || too_many) {
            return;
        }
        if (changes.size() == MOST_CHANGES) {
            too_many = true;
            changes.clear();
            return;
        }
        const auto a = Place(from);
        const auto b = Place(to);
        changes.push_back({{a.first, a.second, b.first, b.second, text.size()}, std::move(text)});
    }

    void NotifyParent(NotificationData scn) override {
        switch (scn.nmhdr.code) {
        case Notification::Modified:
            if (FlagSet(scn.modificationType, ModificationFlags::InsertText) ||
                FlagSet(scn.modificationType, ModificationFlags::DeleteText)) {
                word_stale = true;
            }
            // Before the text goes, while its places can still be found.
            if (FlagSet(scn.modificationType, ModificationFlags::BeforeDelete)) {
                Note(scn.position, scn.position + scn.length, {});
            }
            if (FlagSet(scn.modificationType, ModificationFlags::InsertText)) {
                Note(scn.position, scn.position, std::string(scn.text, static_cast<size_t>(scn.length)));
            }
            break;
        case Notification::CharAdded:
            Added(scn.ch);
            break;
        case Notification::UpdateUI:
            MatchBraces();
            MarkWord();
            break;
        default:
            break;
        }
    }

    // The bracket after the caret or else the one before it, and its other half. -1 is none.
    std::pair<Sci::Position, Sci::Position> BracePair() {
        Sci::Position alone = -1;
        for (const Sci::Position at : {CurrentPosition(), CurrentPosition() - 1}) {
            if (at < 0 || at >= pdoc->Length() || pdoc->CharAt(at) == 0 || !std::strchr("()[]{}", pdoc->CharAt(at))) {
                continue;
            }
            const sptr_t other = Send(Message::BraceMatch, at, 0);
            if (other >= 0) {
                return {at, other};
            }
            if (alone < 0) {
                alone = at;
            }
        }
        return {alone, -1};
    }

    void MatchBraces() {
        const auto [at, other] = BracePair();
        if (at < 0) {
            Send(Message::BraceHighlight, static_cast<uptr_t>(-1), -1);
        } else if (other >= 0) {
            Send(Message::BraceHighlight, at, other);
        } else {
            Send(Message::BraceBadLight, at);
        }
    }

    // The word at the caret, or the one that is selected and nothing else.
    std::string WordAtCaret() {
        // While the same word is selected in several places, the marks show where else it is.
        if (!same_words || (sel.Count() != 1 && sel.RangeMain().Empty())) {
            return {};
        }
        const auto from = sel.RangeMain().Start().Position(), to = sel.RangeMain().End().Position();
        const auto start = pdoc->ExtendWordSelect(from, -1, true);
        const auto end = pdoc->ExtendWordSelect(from, 1, true);
        if (start == end || (from != to && (from != start || to != end))) {
            return {};
        }
        if (pdoc->CountCharacters(start, end) < LEAST_LETTERS) {
            return {};
        }
        std::string out(static_cast<size_t>(end - start), '\0');
        pdoc->GetCharRange(out.data(), start, end - start);
        return out;
    }

    // Marks the word at the caret wherever it is a whole word. One that is there only once gets no mark.
    void MarkWord() {
        // The marks are in the text, so of two editors with the same one the one with the keyboard sets them.
        if (shared && !hasFocus) {
            word_lost = true;
            return;
        }
        std::string now = WordAtCaret();
        if (now == word && !word_lost && !(word_stale && !now.empty())) {
            return;
        }
        word_lost = false;
        word = std::move(now);
        word_stale = false;
        std::vector<Sci::Position> places;
        if (!word.empty()) {
            const std::string all = All();
            const auto size = static_cast<Sci::Position>(word.size());
            for (size_t at = all.find(word); at != std::string::npos; at = all.find(word, at + word.size())) {
                const auto p = static_cast<Sci::Position>(at);
                if (pdoc->IsWordStartAt(p) && pdoc->IsWordEndAt(p + size)) {
                    places.push_back(p);
                }
            }
        }
        Send(Message::SetIndicatorCurrent, SAME_WORD);
        Send(Message::IndicatorClearRange, 0, pdoc->Length());
        if (places.size() > 1) {
            for (const auto p : places) {
                Send(Message::IndicatorFillRange, p, static_cast<sptr_t>(word.size()));
            }
        }
        canvas.dirty = true;
    }
    bool same_words = false;
    bool word_stale = false;
    bool shared = false;
    bool word_lost = false;
    std::string word;

    bool Braces() const { return (Is("cpp") || Is("blood") || Is("rust") || Is("dart") || Is("zig") || Is("css") || Is("json")); }
    bool Is(const char *name) const { return language && std::strcmp(language->name, name) == 0; }

    char LastLetter(Sci::Line line) {
        for (Sci::Position p = pdoc->LineEnd(line) - 1; p >= pdoc->LineStart(line); p--) {
            const char c = pdoc->CharAt(p);
            if (c != ' ' && c != '\t') {
                return c;
            }
        }
        return 0;
    }

    // The numbers of the cursors, in the order of the text.
    std::vector<size_t> InOrder() const {
        std::vector<size_t> out(sel.Count());
        for (size_t r = 0; r < out.size(); r++) {
            out[r] = r;
        }
        std::ranges::sort(out, [&](size_t a, size_t b) { return sel.Range(a) < sel.Range(b); });
        return out;
    }

    // A rectangle becomes a cursor in each line, which then goes its own way.
    void Loosen() {
        if (sel.IsRectangular()) {
            sel.selType = Selection::SelTypes::stream;
        }
    }

    void Added(int ch) {
        if (indenting || (ch != '\n' && ch != '}')) {
            return;
        }
        indenting = true;
        Loosen();
        {
            const UndoGroup group(pdoc, sel.Count() > 1);
            for (const size_t r : InOrder()) {
                Indent(ch, r);
            }
        }
        indenting = false;
    }

    void PutCursor(size_t r, Sci::Position to) {
        if (sel.Count() == 1) {
            SetEmptySelection(to);
        } else {
            sel.Range(r) = SelectionRange(to);
        }
    }

    // A new line starts below the one before it, and deeper after what opens a block.
    void Indent(int ch, size_t r) {
        const Sci::Position caret = sel.Range(r).caret.Position();
        const Sci::Line line = pdoc->SciLineFromPosition(caret);
        const int step = static_cast<int>(Send(Message::GetTabWidth));
        if (ch == '\n' && line > 0) {
            int depth = pdoc->GetLineIndentation(line - 1);
            const char last = LastLetter(line - 1);
            if ((Braces() && (last == '{' || last == '[' || last == '(')) || (Is("python") && last == ':')) {
                depth += step;
            }
            if (depth > 0) {
                const Sci::Position to = pdoc->SetLineIndentation(line, depth);
                PutCursor(r, to);
            }
        }
        if (ch == '}' && Braces() && pdoc->GetLineIndentPosition(line) == caret - 1) {
            const sptr_t open = Send(Message::BraceMatch, caret - 1, 0);
            if (open >= 0) {
                pdoc->SetLineIndentation(line, pdoc->GetLineIndentation(pdoc->SciLineFromPosition(open)));
                PutCursor(r, pdoc->GetLineIndentPosition(line) + 1);
            }
        }
    }

    // What the app asks for

    void Size(double w, double h, double cell_w, double cell_h) {
        if (cell_w != canvas.cell.w || cell_h != canvas.cell.h) {
            canvas.cell = {cell_w, cell_h};
            InvalidateStyleRedraw();
        }
        canvas.client = PRectangle(0, 0, w, h);
        ChangeSize();
        canvas.dirty = true;
    }

    using Lines = std::vector<std::string_view>;
    // Some lines of the text, and those that come in their place.
    struct Patch {
        size_t from, to, new_from, new_to;
    };

    // Each with its end.
    static Lines Split(std::string_view text) {
        Lines out;
        while (!text.empty()) {
            const size_t end = text.find('\n');
            const size_t n = end == std::string_view::npos ? text.size() : end + 1;
            out.push_back(text.substr(0, n));
            text.remove_prefix(n);
        }
        return out;
    }

    // What differs between the lines `p.from` to `p.to` of `a` and `p.new_from` to `p.new_to` of `b`, in order.
    static void Compare(const Lines &a, const Lines &b, Patch p, std::vector<Patch> &out) {
        while (p.from < p.to && p.new_from < p.new_to && a[p.from] == b[p.new_from]) {
            p.from++;
            p.new_from++;
        }
        while (p.from < p.to && p.new_from < p.new_to && a[p.to - 1] == b[p.new_to - 1]) {
            p.to--;
            p.new_to--;
        }
        if (p.from == p.to || p.new_from == p.new_to) {
            if (p.from != p.to || p.new_from != p.new_to) {
                out.push_back(p);
            }
            return;
        }
        // Lines that are there once on each side are the same line. The longest row of them in the same order stays.
        struct Seen {
            size_t old_count = 0, new_count = 0, at = 0;
        };
        std::unordered_map<std::string_view, Seen> seen;
        for (size_t i = p.from; i < p.to; i++) {
            auto &line = seen[a[i]];
            line.old_count++;
            line.at = i;
        }
        for (size_t i = p.new_from; i < p.new_to; i++) {
            seen[b[i]].new_count++;
        }
        struct Pair {
            size_t old_line, new_line, before;
        };
        constexpr size_t NONE = static_cast<size_t>(-1);
        std::vector<Pair> pairs;
        std::vector<size_t> ends;
        for (size_t i = p.new_from; i < p.new_to; i++) {
            const Seen &line = seen[b[i]];
            if (line.old_count != 1 || line.new_count != 1) {
                continue;
            }
            const auto place = std::lower_bound(ends.begin(), ends.end(), line.at,
                                                [&](size_t pair, size_t at) { return pairs[pair].old_line < at; });
            pairs.push_back({line.at, i, place == ends.begin() ? NONE : *(place - 1)});
            if (place == ends.end()) {
                ends.push_back(pairs.size() - 1);
            } else {
                *place = pairs.size() - 1;
            }
        }
        if (!ends.empty()) {
            std::vector<Pair> kept;
            for (size_t i = ends.back(); i != NONE; i = pairs[i].before) {
                kept.push_back(pairs[i]);
            }
            size_t from = p.from, new_from = p.new_from;
            for (auto k = kept.rbegin(); k != kept.rend(); ++k) {
                Compare(a, b, {from, k->old_line, new_from, k->new_line}, out);
                from = k->old_line + 1;
                new_from = k->new_line + 1;
            }
            Compare(a, b, {from, p.to, new_from, p.new_to}, out);
            return;
        }
        // As many lines as before are most likely the same ones, as after Replace All.
        if (p.to - p.from == p.new_to - p.new_from) {
            for (size_t i = 0; i < p.to - p.from; i++) {
                if (a[p.from + i] != b[p.new_from + i]) {
                    out.push_back({p.from + i, p.from + i + 1, p.new_from + i, p.new_from + i + 1});
                }
            }
            return;
        }
        out.push_back(p);
    }

    // The text as the app has it. Only what differs is replaced, as one step to undo.
    void Take(std::string_view text) {
        const std::string now = All();
        const Lines before = Split(now), after = Split(text);
        std::vector<Patch> patches;
        Compare(before, after, {0, before.size(), 0, after.size()}, patches);
        if (patches.empty()) {
            return;
        }
        const auto start = [](const Lines &lines, size_t i, std::string_view all) {
            return i < lines.size() ? static_cast<size_t>(lines[i].data() - all.data()) : all.size();
        };
        quiet = true;
        {
            const bool wasReadOnly = pdoc->IsReadOnly();
            pdoc->SetReadOnly(false);
            const UndoGroup group(pdoc);
            // From the end, so the places before it stay.
            for (auto p = patches.rbegin(); p != patches.rend(); ++p) {
                const size_t from = start(before, p->from, now);
                const size_t new_from = start(after, p->new_from, text);
                Replace(static_cast<Sci::Position>(from),
                        std::string_view(now).substr(from, start(before, p->to, now) - from),
                        text.substr(new_from, start(after, p->new_to, text) - new_from));
            }
            pdoc->SetReadOnly(wasReadOnly);
        }
        quiet = false;
    }

    // Leaves out what both begin and end with, without cutting a letter.
    void Replace(Sci::Position at, std::string_view old, std::string_view fresh) {
        const auto inside = [](std::string_view s, size_t i) {
            return i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80;
        };
        size_t from = 0;
        while (from < old.size() && from < fresh.size() && old[from] == fresh[from]) {
            from++;
        }
        while (from > 0 && (inside(old, from) || inside(fresh, from))) {
            from--;
        }
        size_t tail = 0;
        while (tail < old.size() - from && tail < fresh.size() - from &&
               old[old.size() - 1 - tail] == fresh[fresh.size() - 1 - tail]) {
            tail++;
        }
        while (tail > 0 && inside(old, old.size() - tail)) {
            tail--;
        }
        at += static_cast<Sci::Position>(from);
        pdoc->DeleteChars(at, static_cast<Sci::Position>(old.size() - tail - from));
        const auto piece = fresh.substr(from, fresh.size() - tail - from);
        pdoc->InsertString(at, piece);
    }

    static std::string Clean(std::string_view text) {
        std::string out;
        for (size_t i = 0; i < text.size(); i++) {
            if (text[i] != '\r') {
                out += text[i];
            } else if (i + 1 == text.size() || text[i + 1] != '\n') {
                out += '\n';
            }
        }
        return out;
    }

    // Puts a pair around all that is selected.
    bool Wrap(char open) {
        static constexpr std::string_view opens = "\"'`([{", closes = "\"'`)]}";
        const auto pair = opens.find(open);
        if (pair == std::string_view::npos || sel.Empty()) {
            return false;
        }
        Loosen();
        const UndoGroup group(pdoc);
        for (size_t r = 0; r < sel.Count(); r++) {
            if (sel.Range(r).Empty()) {
                continue;
            }
            // Scintilla moves the other ranges along.
            const auto from = sel.Range(r).Start().Position(), to = sel.Range(r).End().Position();
            pdoc->InsertString(to, closes.substr(pair, 1));
            pdoc->InsertString(from, opens.substr(pair, 1));
            sel.Range(r) = SelectionRange(to + 2);
        }
        SetLastXChosen();
        EnsureCaretVisible();
        return true;
    }

    // Goes to the other half of the bracket at the caret, or selects all from the one to the other.
    void Match(bool select) {
        pdoc->EnsureStyledTo(pdoc->Length());
        const auto [at, other] = BracePair();
        if (other < 0) {
            return;
        }
        if (!select) {
            SetEmptySelection(other);
        } else if (other > at) {
            SetSelection(other + 1, at);
        } else {
            SetSelection(other, at + 1);
        }
        SetLastXChosen();
        Reveal();
    }

    void Type(std::string_view text) {
        const std::string clean = Clean(text);
        if (clean.size() == 1 && Wrap(clean[0])) {
            return;
        }
        // Scintilla joins letters to one step to undo only for a single cursor.
        const bool several = sel.Count() > 1;
        if (several) {
            pdoc->BeginUndoAction(!typed_at.empty() && typed_at == Carets() && typed_length == pdoc->Length() && !pdoc->IsSavePoint());
        }
        InsertCharacter(clean, CharacterSource::DirectInput);
        typed_at.clear();
        if (several) {
            pdoc->EndUndoAction();
            typed_at = Carets();
            typed_length = pdoc->Length();
        }
    }

    // Empty when something is selected.
    std::vector<Sci::Position> Carets() const {
        std::vector<Sci::Position> out;
        for (size_t r = 0; r < sel.Count(); r++) {
            if (!sel.Range(r).Empty()) {
                return {};
            }
            out.push_back(sel.Range(r).caret.Position());
        }
        return out;
    }
    // Where the last letter has left the cursors, and how long the text was then.
    std::vector<Sci::Position> typed_at;
    Sci::Position typed_length = 0;

    // Several cursors

    std::string TextOf(const SelectionRange &r) const { return RangeText(r.Start().Position(), r.End().Position()); }

    void One() {
        if (sel.IsRectangular()) {
            SetEmptySelection(CurrentPosition());
        } else {
            sel.DropAdditionalRanges();
        }
        canvas.dirty = true;
    }

    // Selects the word at the cursor, and after that the next place, or `all` places, with the same text. A word that
    // was found so is looked for as a whole word.
    void AddSame(bool all) {
        Loosen();
        if (sel.RangeMain().Empty()) {
            const auto at = CurrentPosition();
            const auto start = pdoc->ExtendWordSelect(at, -1, true), end = pdoc->ExtendWordSelect(at, 1, true);
            if (start == end) {
                return;
            }
            sel.RangeMain() = SelectionRange(end, start);
            whole = TextOf(sel.RangeMain());
            canvas.dirty = true;
            if (!all) {
                return;
            }
        }
        const auto from = sel.RangeMain().Start().Position(), to = sel.RangeMain().End().Position();
        const std::string text = TextOf(sel.RangeMain());
        const bool words = text == whole && pdoc->IsWordStartAt(from) && pdoc->IsWordEndAt(to);
        const auto flags = words ? FindOption::MatchCase | FindOption::WholeWord : FindOption::MatchCase;
        const size_t main = sel.Main();
        std::vector<Sci::Position> taken;
        for (size_t r = 0; r < sel.Count(); r++) {
            taken.push_back(sel.Range(r).Start().Position());
        }
        std::ranges::sort(taken);
        // Behind the last one that was added, and then from the start of the text.
        for (const auto &part : {std::pair{to, pdoc->Length()}, std::pair{Sci::Position{0}, from}}) {
            for (auto at = part.first; sel.Count() < MOST_CURSORS;) {
                auto length = static_cast<Sci::Position>(text.size());
                const auto found = pdoc->FindText(at, part.second, text.c_str(), flags, &length);
                if (found < 0) {
                    break;
                }
                at = found + length;
                if (std::ranges::binary_search(taken, found)) {
                    continue;
                }
                sel.AddSelectionWithoutTrim(SelectionRange(at, found));
                if (!all) {
                    sel.RemoveDuplicates();
                    Shown();
                    return;
                }
            }
        }
        sel.SetMain(main);
        canvas.dirty = true;
    }

    void Shown() {
        SetLastXChosen();
        Reveal();
        canvas.dirty = true;
    }

    // One more cursor in the line above the first one, or below the last one. It keeps to the same column past lines
    // that are shorter.
    void AddLine(bool down) {
        Loosen();
        const auto order = InOrder();
        const SelectionPosition at = sel.Range(down ? order.back() : order.front()).caret;
        const SelectionPosition to = PositionUpOrDown(at, down ? 1 : -1, lastXChosen);
        if (pcs->DisplayFromDoc(pdoc->SciLineFromPosition(to.Position())) == pcs->DisplayFromDoc(pdoc->SciLineFromPosition(at.Position())) && !Wrapping()) {
            return;
        }
        if (to == at) {
            return;
        }
        sel.AddSelection(SelectionRange(to));
        sel.RemoveDuplicates();
        Reveal();
        canvas.dirty = true;
    }

    // 0 the next place with the same text, 1 all of them, 2 a cursor above, 3 one below, 4 only the main one.
    void Several(uint32_t what) {
        switch (what) {
        case 0: AddSame(false); break;
        case 1: AddSame(true); break;
        case 2: AddLine(false); break;
        case 3: AddLine(true); break;
        default: One();
        }
    }

    // All that is selected, each part in a line of its own.
    void Gather() {
        gathered.clear();
        bool first = true;
        for (const size_t r : InOrder()) {
            if (!sel.Range(r).Empty()) {
                if (!first) {
                    gathered += '\n';
                }
                gathered += TextOf(sel.Range(r));
                first = false;
            }
        }
    }

    // Each cursor gets the whole text, or its own line when there are as many.
    void PasteText(std::string_view text) {
        if (pdoc->IsReadOnly()) {
            return;
        }
        Loosen();
        const std::string clean = Clean(text);
        std::vector<std::string_view> lines;
        for (size_t from = 0;;) {
            const auto end = clean.find('\n', from);
            lines.push_back(std::string_view(clean).substr(from, end == std::string::npos ? end : end - from));
            if (end == std::string::npos) {
                break;
            }
            from = end + 1;
        }
        if (lines.size() == sel.Count() + 1 && lines.back().empty()) {
            lines.pop_back();
        }
        const bool each = lines.size() == sel.Count();
        const UndoGroup group(pdoc);
        size_t n = 0;
        for (const size_t r : InOrder()) {
            Put(r, sel.Range(r).Start().Position(), each ? lines[n] : std::string_view(clean));
            n++;
        }
        Shown();
    }

    // Puts a text in place of all from there to the end of a selection. The other cursors move along.
    void Put(size_t r, Sci::Position from, std::string_view text) {
        pdoc->DeleteChars(from, sel.Range(r).End().Position() - from);
        const auto length = pdoc->InsertString(from, text);
        sel.Range(r) = SelectionRange(from + length);
    }

    // Completes the word at each cursor that stands behind the same letters as the main one.
    void Complete(std::string_view typed, std::string_view word) {
        if (pdoc->IsReadOnly()) {
            return;
        }
        Loosen();
        const UndoGroup group(pdoc);
        for (const size_t r : InOrder()) {
            const auto at = sel.Range(r).caret.Position(), from = at - static_cast<Sci::Position>(typed.size());
            if (sel.Range(r).Empty() && from >= 0 && RangeText(from, at) == typed) {
                Put(r, from, word);
            }
        }
        Shown();
    }

    std::string gathered;
    // The word that `AddSame` has selected itself.
    std::string whole;

    bool Key(int key, int mods) {
        bool consumed = false;
        KeyDownWithModifiers(static_cast<Keys>(key), static_cast<KeyMod>(mods), &consumed);
        return consumed;
    }

    void Mouse(int kind, double x, double y, int clicks, int mods) {
        const Point at(x, y);
        if (kind == 3) {
            // A selection that was clicked stays, for the menu.
            if (!PointInSelection(at) && !PointInSelMargin(at)) {
                SetEmptySelection(PositionFromLocation(at));
            }
            return;
        }
        // The app has counted the clicks already: this makes Scintilla count the same.
        clock += kind == 0 && clicks <= 1 ? 10000 : 1;
        // Alt adds a cursor, for which Scintilla has Ctrl, and with Shift it selects a rectangle. What Ctrl does in the
        // text is up to the app.
        constexpr int SHIFT = 1, CTRL = 2, ALT = 4;
        if (!PointInSelMargin(at)) {
            mods = (mods & ALT) == 0 ? mods & SHIFT : (mods & SHIFT) != 0 ? SHIFT | ALT : CTRL;
        }
        const auto m = static_cast<KeyMod>(mods);
        if (kind == 0) {
            ButtonDownWithModifiers(at, clock, m);
        } else if (kind == 1) {
            ButtonMoveWithModifiers(at, clock, m);
        } else {
            ButtonUpWithModifiers(at, clock, m);
        }
    }

    // With `preprocessor`, what "#if 0" turns off looks like a comment.
    bool SetLanguage(std::string_view name, bool preprocessor) {
        language = nullptr;
        ILexer5 *lexer = nullptr;
        for (const Language &l : languages) {
            if (name == l.name) {
                language = &l;
                lexer = l.module->Create();
            }
        }
        const bool off = preprocessor && Is("cpp");
        if (off) {
            lexer = with_off(lexer);
        }
        // Scintilla owns the lexer from here on.
        Send(Message::SetILexer, 0, reinterpret_cast<sptr_t>(lexer));
        if (lexer) {
            for (const char *p : {"fold", "fold.comment", "fold.preprocessor", "fold.html", "fold.cpp.comment.explicit",
                                  // The whole line of a heading, and not only its "#".
                                  "lexer.markdown.header.eolfill"}) {
                Send(Message::SetProperty, reinterpret_cast<uptr_t>(p), reinterpret_cast<sptr_t>("1"));
            }
            Send(Message::SetProperty, reinterpret_cast<uptr_t>("fold.compact"), reinterpret_cast<sptr_t>("0"));
            // It would take every macro as not defined, see preprocessor.cxx.
            Send(Message::SetProperty, reinterpret_cast<uptr_t>("lexer.cpp.track.preprocessor"), reinterpret_cast<sptr_t>("0"));
        }
        for (int s = 0; language && s <= STYLE_MAX; s++) {
            letters[s] = off && (s & OFF_STYLE) ? 'c' : letter_of(*language, lexer, s);
        }
        Paints();
        return language != nullptr;
    }

    void SetColours(const uint32_t *values, size_t count) {
        for (size_t i = 0; i < colours.size() && i < count; i++) {
            colours[i] = ColourRGBA(static_cast<int>(values[i]));
        }
        Paints();
    }

    // Shows the text of another editor. Both change it, undo what the other did, and keep their own caret and folding.
    void Share(Port &other) {
        Send(Message::SetDocPointer, 0, other.Send(Message::GetDocPointer));
        language = other.language;
        letters = other.letters;
        shared = other.shared = true;
        Told();
        Paints();
        if (other.Send(Message::GetChangeHistory) != SC_CHANGE_HISTORY_DISABLED) {
            History();
        }
    }

    char Letter(int style) { return language ? letters[style] : '.'; }

    void Paints() {
        const auto fore = [&](int style, ColourRGBA c) { Send(Message::StyleSetFore, style, c.OpaqueRGB()); };
        fore(STYLE_DEFAULT, colours[Text]);
        Send(Message::StyleSetBack, STYLE_DEFAULT, colours[Base].OpaqueRGB());
        Send(Message::StyleClearAll);
        for (int s = 0; language && s < STYLE_MAX; s++) {
            if (s >= STYLE_DEFAULT && s <= STYLE_LASTPREDEFINED) {
                continue;
            }
            Colour c = Text;
            switch (Letter(s)) {
            case 'c': c = Comment; break;
            case 'k': c = Keyword; break;
            case 's': c = String; break;
            case 'n': c = Number; break;
            case 'p': c = Pre; break;
            case 't': c = Colour::Type; break;
            case 'e': c = Error; break;
            case 'h': c = Heading; break;
            case 'a': c = Colour::Added; break;
            case 'r': c = Colour::Removed; break;
            case 'd': c = Dim; break;
            default: continue;
            }
            fore(s, colours[c]);
        }
        fore(STYLE_LINENUMBER, colours[Dim]);
        Send(Message::StyleSetBack, STYLE_LINENUMBER, colours[Base].OpaqueRGB());
        // It is a picture with two colours in turn, and `GridSurface` keeps the first.
        fore(STYLE_INDENTGUIDE, colours[Guide]);
        Send(Message::StyleSetBack, STYLE_INDENTGUIDE, colours[Guide].OpaqueRGB());
        Send(Message::SetEdgeColour, colours[Guide].OpaqueRGB());
        fore(STYLE_BRACELIGHT, colours[Accent]);
        fore(STYLE_BRACEBAD, colours[Error]);
        const auto element = [&](int e, ColourRGBA c) { Send(Message::SetElementColour, e, c.AsInteger()); };
        element(SC_ELEMENT_SELECTION_BACK, colours[Select]);
        element(SC_ELEMENT_SELECTION_ADDITIONAL_BACK, colours[Select]);
        element(SC_ELEMENT_SELECTION_INACTIVE_BACK, colours[Select]);
        element(SC_ELEMENT_SELECTION_INACTIVE_ADDITIONAL_BACK, colours[Select]);
        element(SC_ELEMENT_CARET, colours[Accent]);
        element(SC_ELEMENT_CARET_ADDITIONAL, colours[Accent]);
        element(SC_ELEMENT_WHITE_SPACE, colours[Space]);
        Send(Message::SetSelectionLayer, SC_LAYER_UNDER_TEXT);
        Send(Message::SetCaretLineLayer, SC_LAYER_UNDER_TEXT);
        Send(Message::SetFoldMarginColour, 1, colours[Base].OpaqueRGB());
        Send(Message::SetFoldMarginHiColour, 1, colours[Base].OpaqueRGB());
        for (int m = SC_MARKNUM_FOLDEREND; m <= SC_MARKNUM_FOLDEROPEN; m++) {
            Send(Message::MarkerSetFore, m, colours[Base].OpaqueRGB());
            Send(Message::MarkerSetBack, m, colours[Dim].OpaqueRGB());
        }
        for (int m = SC_MARKNUM_HISTORY_REVERTED_TO_ORIGIN; m <= SC_MARKNUM_HISTORY_REVERTED_TO_MODIFIED; m++) {
            Send(Message::MarkerSetBack, m, colours[Changed].OpaqueRGB());
        }
        const Colour problems[PROBLEMS] = {Error, Changed, Dim};
        for (int kind = 0; kind < PROBLEMS; kind++) {
            Send(Message::MarkerSetFore, problem_mark(kind), colours[problems[kind]].OpaqueRGB());
            Send(Message::MarkerSetBack, problem_mark(kind), colours[problems[kind]].OpaqueRGB());
            Send(Message::IndicSetFore, PROBLEM_LINE + kind, colours[problems[kind]].OpaqueRGB());
        }
        for (int m = 0; m < LINE_MARKS; m++) {
            const auto c = colours[AddedLine + m];
            Send(Message::MarkerSetBack, LINE_MARK + m, c.OpaqueRGB());
            Send(Message::MarkerSetAlpha, LINE_MARK + m, c.GetAlpha());
            Send(Message::MarkerSetLayer, LINE_MARK + m, SC_LAYER_UNDER_TEXT);
        }
        Send(Message::IndicSetFore, SAME_WORD, colours[Same].OpaqueRGB());
        Send(Message::IndicSetAlpha, SAME_WORD, colours[Same].GetAlpha());
        Send(Message::IndicSetOutlineAlpha, SAME_WORD, std::min(255u, colours[Same].GetAlpha() * 2u));
        canvas.dirty = true;
    }

    // Bits: 1 line numbers, 2 folding, 4 wrap, 8 white space, 16 current line, 32 the keyboard, 64 read only, 128 changed lines,
    // 256 the word at the caret, 512 lines for the indentation, 1024 a place for the marks of problems. `edge` is the column of a line, or 0.
    void Options(uint32_t bits, uint32_t tab, uint32_t edge) {
        Send(Message::SetIndentationGuides, bits & 512 ? SC_IV_LOOKBOTH : SC_IV_NONE);
        Send(Message::SetEdgeMode, edge ? EDGE_LINE : EDGE_NONE);
        Send(Message::SetEdgeColumn, edge);
        Send(Message::SetTabWidth, tab);
        Send(Message::SetMarginWidthN, PROBLEMS_MARGIN, bits & 1024 ? 12 : 0);
        Send(Message::SetMarginWidthN, FOLD_MARGIN, bits & 2 ? 16 : 0);
        Send(Message::SetMarginWidthN, CHANGES_MARGIN, bits & 128 ? 3 : 0);
        marks = bits & 128;
        if (Send(Message::GetChangeHistory) != SC_CHANGE_HISTORY_DISABLED) {
            History();
        }
        if (!(bits & 2)) {
            Send(Message::FoldAll, SC_FOLDACTION_EXPAND);
        }
        Send(Message::SetWrapMode, bits & 4 ? SC_WRAP_WORD : SC_WRAP_NONE);
        Send(Message::SetViewWS, bits & 8 ? SCWS_VISIBLEALWAYS : SCWS_INVISIBLE);
        if (bits & 16) {
            Send(Message::SetElementColour, SC_ELEMENT_CARET_LINE_BACK, colours[Line].AsInteger());
        } else {
            Send(Message::ResetElementColour, SC_ELEMENT_CARET_LINE_BACK);
        }
        numbers = bits & 1;
        same_words = bits & 256;
        Send(Message::SetReadOnly, bits & 64 ? 1 : 0);
        SetFocusState(bits & 32);
        // Scintilla tells about the caret only when it has moved.
        MarkWord();
        canvas.dirty = true;
    }
    bool numbers = false;
    bool marks = false;

    // What each line of a text without a language is: 1 added, 2 removed, 3 a heading, 4 a heading that begins a block,
    // 5 one that begins a part of a block, and 0 for the rest. All blocks are open then.
    void Kinds(const uint8_t *kinds, size_t count) {
        Send(Message::FoldAll, SC_FOLDACTION_EXPAND);
        for (int m = LINE_MARK; m < LINE_MARK + LINE_MARKS; m++) {
            Send(Message::MarkerDeleteAll, m);
        }
        int depth = 0;
        for (Sci::Line l = 0; l < pdoc->LinesTotal(); l++) {
            const int kind = static_cast<size_t>(l) < count ? kinds[l] : 0;
            const bool begins = kind == 4 || kind == 5;
            if (begins) {
                depth = kind - 4;
            }
            pdoc->SetLevel(l, (SC_FOLDLEVELBASE + depth) | (begins ? SC_FOLDLEVELHEADERFLAG : 0));
            depth += begins ? 1 : 0;
            if (kind > 0) {
                Send(Message::MarkerAdd, l, LINE_MARK + std::min(kind, LINE_MARKS) - 1);
            }
        }
        canvas.dirty = true;
    }

    void NoProblems() {
        for (int kind = 0; kind < PROBLEMS; kind++) {
            Send(Message::MarkerDeleteAll, problem_mark(kind));
            Send(Message::SetIndicatorCurrent, PROBLEM_LINE + kind);
            Send(Message::IndicatorClearRange, 0, pdoc->Length());
        }
        canvas.dirty = true;
    }

    // Marks a range and its line, and returns the handle of the mark. Both move with the text. Of a range with more
    // lines only the first one is underlined: some are as long as a function.
    sptr_t Problem(uint32_t kind, const Change &c) {
        if (kind >= PROBLEMS) {
            return -1;
        }
        auto from = Offset(c.from_line, c.from_col);
        const auto line = pdoc->SciLineFromPosition(from);
        const auto end = pdoc->LineEnd(line);
        auto to = std::min(Offset(c.to_line, c.to_col), end);
        if (to <= from) {
            // A place without a width: the word there, or else the letter before it.
            to = std::min(pdoc->ExtendWordSelect(from, 1), end);
            if (to <= from) {
                from = std::max(pdoc->LineStart(line), pdoc->NextPosition(from, -1));
            }
        }
        if (to > from) {
            Send(Message::SetIndicatorCurrent, PROBLEM_LINE + kind);
            Send(Message::IndicatorFillRange, from, to - from);
        }
        canvas.dirty = true;
        return Send(Message::MarkerAdd, line, problem_mark(static_cast<int>(kind)));
    }

    // Without the marks the changes are still followed, for when they are wanted again.
    void History() {
        Send(Message::SetChangeHistory, SC_CHANGE_HISTORY_ENABLED | (marks ? SC_CHANGE_HISTORY_MARKERS : 0));
        canvas.dirty = true;
    }

    // The text is the one on the disk. The first time also begins to follow the changes.
    void Saved(bool first) {
        if (first) {
            Send(Message::EmptyUndoBuffer);
        }
        Send(Message::SetSavePoint);
        if (first) {
            History();
        }
        canvas.dirty = true;
    }

    void Now(State &s) {
        // Wide enough for the last number, and it does not jump while a small file grows.
        int digits = 3;
        for (auto n = pdoc->LinesTotal(); n >= 1000; n /= 10) {
            digits++;
        }
        const int width = numbers ? static_cast<int>(std::ceil((digits + 1) * canvas.cell.w)) : 0;
        if (Send(Message::GetMarginWidthN, LINES_MARGIN) != width) {
            Send(Message::SetMarginWidthN, LINES_MARGIN, width);
        }
        RefreshStyleData();
        // There is no idle time to wrap the rest in, and the scroll bar needs to know every row.
        if (Wrapping()) {
            WrapLines(WrapScope::wsAll);
        }
        const auto a = Place(sel.MainAnchor());
        const auto c = Place(sel.MainCaret());
        s = {a.first, a.second, c.first, c.second, static_cast<uint64_t>(std::max<Sci::Line>(topLine, 0)),
             static_cast<uint64_t>(pcs->LinesDisplayed()), xOffset / canvas.cell.w,
             static_cast<double>(vs.fixedColumnWidth)};
        s.steps = (pdoc->CanUndo() ? 1 : 0) + (pdoc->CanRedo() ? 2 : 0);
        const Point caret = PointMainCaret();
        s.caret_x = caret.x;
        s.caret_y = caret.y;
        s.cursors = sel.Count();
    }

    void Scroll(uint64_t first, double left) {
        ScrollTo(static_cast<Sci::Line>(first));
        HorizontalScrollTo(static_cast<int>(std::lround(left * canvas.cell.w)));
    }

    void SelectPlaces(const State &s) {
        sel.Clear();
        SetSelection(Offset(s.caret_line, s.caret_col), Offset(s.anchor_line, s.anchor_col));
        SetLastXChosen();
        canvas.dirty = true;
    }

    void Reveal() {
        EnsureLineVisible(pdoc->SciLineFromPosition(CurrentPosition()), false);
        // A place far away comes to the middle, one near by moves the text as little as it can.
        const auto row = pcs->DisplayFromDoc(pdoc->SciLineFromPosition(CurrentPosition()));
        const auto shown = LinesOnScreen();
        if (row < topLine - shown || row > topLine + 2 * shown) {
            VerticalCentreCaret();
        }
        EnsureCaretVisible();
    }

    // The block that a line is in, or that begins there. -1 is none.
    Sci::Line BlockOf(Sci::Line line) {
        return LevelIsHeader(pdoc->GetFoldLevel(line)) ? line : pdoc->GetFoldParent(line);
    }

    // 0 the block of the caret, 1 opens it, 2 the one or the other, 3 the outer blocks, 4 opens all.
    void Fold(uint32_t what) {
        pdoc->EnsureStyledTo(pdoc->Length());
        const auto caret = pdoc->SciLineFromPosition(CurrentPosition());
        auto line = BlockOf(caret);
        switch (what) {
        case 0:
            // Again on a folded block takes the one around it.
            while (line >= 0 && !pcs->GetExpanded(line)) {
                line = pdoc->GetFoldParent(line);
            }
            FoldLine(line, FoldAction::Contract);
            break;
        case 1:
            for (line = caret; line >= 0 && pcs->GetExpanded(line);) {
                line--;
            }
            FoldLine(line, FoldAction::Expand);
            break;
        case 2: FoldLine(line, FoldAction::Toggle); break;
        case 3: {
            const auto below = [&](Sci::Line parent) {
                std::vector<Sci::Line> out;
                for (Sci::Line l = 0; l < pdoc->LinesTotal(); l++) {
                    if (LevelIsHeader(pdoc->GetFoldLevel(l)) && pdoc->GetFoldParent(l) == parent) {
                        out.push_back(l);
                    }
                }
                return out;
            };
            auto all = below(-1);
            // A single one is a namespace or a class: what is in it says more.
            if (all.size() == 1) {
                auto inner = below(all[0]);
                if (!inner.empty()) {
                    all = std::move(inner);
                }
            }
            for (const auto l : all) {
                FoldLine(l, FoldAction::Contract);
            }
            break;
        }
        default: FoldAll(FoldAction::Expand);
        }
        // A caret in hidden text goes to the line that stands for it.
        auto at = pdoc->SciLineFromPosition(CurrentPosition());
        if (!pcs->GetVisible(at)) {
            while (at > 0 && !pcs->GetVisible(at)) {
                at = pdoc->GetFoldParent(at);
            }
            SetEmptySelection(pdoc->LineEndPosition(pdoc->LineStart(std::max<Sci::Line>(at, 0))));
            SetLastXChosen();
        }
        EnsureCaretVisible();
        canvas.dirty = true;
    }

    // Whether there is something new to draw.
    bool Draw() {
        // The list of what to draw changes nothing by itself, but colouring can ask for another turn.
        NotifyUpdateUI();
        if (!canvas.dirty) {
            return false;
        }
        for (int i = 0; i < 3 && canvas.dirty; i++) {
            canvas.dirty = false;
            canvas.ops.clear();
            canvas.text.clear();
            GridSurface surface;
            surface.Init(&canvas, &canvas);
            paintState = PaintState::painting;
            rcPaint = canvas.client;
            paintingAllText = true;
            Paint(&surface, rcPaint);
            if (paintState == PaintState::abandoned) {
                canvas.dirty = true;
            }
            paintState = PaintState::notPainting;
        }
        return true;
    }

    const std::vector<Op> &Ops() const { return canvas.ops; }
    const std::string &Written() const { return canvas.text; }
    bool TooMany() const { return too_many; }
    const std::vector<std::pair<Change, std::string>> &Changes() const { return changes; }
    void Told() {
        changes.clear();
        too_many = false;
    }
    std::string All() const {
        std::string out(static_cast<size_t>(pdoc->Length()), '\0');
        pdoc->GetCharRange(out.data(), 0, pdoc->Length());
        return out;
    }
};

Port *port(uint64_t h) { return reinterpret_cast<Port *>(static_cast<uintptr_t>(h)); }

size_t give(const std::string &s, uint8_t *to, size_t room) {
    const size_t n = std::min(s.size(), room);
    if (n > 0) {
        std::memcpy(to, s.data(), n);
    }
    return n;
}

std::string_view view(const uint8_t *p, size_t n) { return {reinterpret_cast<const char *>(p), n}; }

}

// No exception may leave this file. The only ones are for memory that ran out, or a lexer's fault,
// and the editor goes on without what it was asked for.
#define SAFE(body) try { body } catch (...) {}

extern "C" {

uint64_t cp_sci_new() {
    SAFE(return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(new Port()));)
    return 0;
}
void cp_sci_share(uint64_t h, uint64_t other) { SAFE(port(h)->Share(*port(other));) }
void cp_sci_free(uint64_t h) { SAFE(delete port(h);) }
int64_t cp_sci_send(uint64_t h, uint32_t message, uint64_t w, int64_t l) {
    SAFE(return port(h)->Send(static_cast<Message>(message), static_cast<uptr_t>(w), static_cast<sptr_t>(l));)
    return 0;
}
void cp_sci_size(uint64_t h, float w, float height, float cell_w, float cell_h) { SAFE(port(h)->Size(w, height, cell_w, cell_h);) }
void cp_sci_take(uint64_t h, const uint8_t *text, size_t n) { SAFE(port(h)->Take(view(text, n));) }
void cp_sci_saved(uint64_t h, uint32_t first) { SAFE(port(h)->Saved(first != 0);) }
void cp_sci_type(uint64_t h, const uint8_t *text, size_t n) { SAFE(port(h)->Type(view(text, n));) }
uint32_t cp_sci_key(uint64_t h, int32_t key, int32_t mods) {
    SAFE(return port(h)->Key(key, mods);)
    return 0;
}
void cp_sci_mouse(uint64_t h, int32_t kind, float x, float y, int32_t clicks, int32_t mods) { SAFE(port(h)->Mouse(kind, x, y, clicks, mods);) }
uint32_t cp_sci_language(uint64_t h, const uint8_t *name, size_t n, uint32_t preprocessor) {
    SAFE(return port(h)->SetLanguage(view(name, n), preprocessor != 0);)
    return 0;
}
void cp_sci_words(uint64_t h, uint32_t list, const uint8_t *words, size_t n) { SAFE(port(h)->SendText(Message::SetKeyWords, list, std::string(view(words, n)));) }
void cp_sci_colours(uint64_t h, const uint32_t *colours, size_t n) { SAFE(port(h)->SetColours(colours, n);) }
void cp_sci_options(uint64_t h, uint32_t bits, uint32_t tab, uint32_t edge) { SAFE(port(h)->Options(bits, tab, edge);) }
void cp_sci_kinds(uint64_t h, const uint8_t *kinds, size_t n) { SAFE(port(h)->Kinds(kinds, n);) }
void cp_sci_no_problems(uint64_t h) { SAFE(port(h)->NoProblems();) }
int64_t cp_sci_problem(uint64_t h, uint32_t kind, const Change *c) {
    SAFE(return port(h)->Problem(kind, *c);)
    return -1;
}
void cp_sci_state(uint64_t h, State *s) { SAFE(port(h)->Now(*s);) }
void cp_sci_select(uint64_t h, const State *s) { SAFE(port(h)->SelectPlaces(*s);) }
void cp_sci_scroll(uint64_t h, uint64_t first, float left) { SAFE(port(h)->Scroll(first, left);) }
uint64_t cp_sci_blink(uint64_t h, uint64_t now) {
    SAFE(return port(h)->Blink(now);)
    return 0;
}
void cp_sci_reveal(uint64_t h) { SAFE(port(h)->Reveal();) }
void cp_sci_fold(uint64_t h, uint32_t what) { SAFE(port(h)->Fold(what);) }
void cp_sci_match(uint64_t h, uint32_t select) { SAFE(port(h)->Match(select != 0);) }

// How many changes there are, or the largest number when the whole text has to be taken.
void cp_sci_several(uint64_t h, uint32_t what) { SAFE(port(h)->Several(what);) }
void cp_sci_paste(uint64_t h, const uint8_t *text, size_t n) { SAFE(port(h)->PasteText(view(text, n));) }
void cp_sci_complete(uint64_t h, const uint8_t *typed, size_t n, const uint8_t *word, size_t m) { SAFE(port(h)->Complete(view(typed, n), view(word, m));) }
size_t cp_sci_gather(uint64_t h) {
    SAFE(port(h)->Gather(); return port(h)->gathered.size();)
    return 0;
}
size_t cp_sci_gathered(uint64_t h, uint8_t *to, size_t room) { return give(port(h)->gathered, to, room); }
uint32_t cp_sci_changes(uint64_t h) { return port(h)->TooMany() ? UINT32_MAX : static_cast<uint32_t>(port(h)->Changes().size()); }
void cp_sci_change(uint64_t h, uint32_t i, Change *c) { *c = port(h)->Changes()[i].first; }
size_t cp_sci_change_text(uint64_t h, uint32_t i, uint8_t *to, size_t room) { return give(port(h)->Changes()[i].second, to, room); }
void cp_sci_told(uint64_t h) { port(h)->Told(); }
size_t cp_sci_text(uint64_t h, uint8_t *to, size_t room) {
    SAFE(return give(port(h)->All(), to, room);)
    return 0;
}

uint32_t cp_sci_draw(uint64_t h) {
    SAFE(return port(h)->Draw();)
    return 0;
}
size_t cp_sci_ops(uint64_t h) { return port(h)->Ops().size(); }
void cp_sci_op_list(uint64_t h, Op *to, size_t room) {
    const auto &ops = port(h)->Ops();
    std::copy_n(ops.begin(), std::min(room, ops.size()), to);
}
size_t cp_sci_written(uint64_t h) { return port(h)->Written().size(); }
size_t cp_sci_written_text(uint64_t h, uint8_t *to, size_t room) { return give(port(h)->Written(), to, room); }
}
