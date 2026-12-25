from conan import ConanFile
from conan.tools.cmake import CMakeDeps, CMakeToolchain


# The libraries codepointer uses. The recipes of all of these are in recipes/. Run
# conan-create-all.sh (or conan-create-all.bat) to build them, see hack.md.
class CodepointerConan(ConanFile):
    settings = "os", "compiler", "build_type", "arch"
    requires = (
        "command-palette-widget/0.2",
        "image-viewer/0.2",
        "kodoterm/0.1",
        "lsp-framework/2.0.0",
        "qhexview/5.0",
        "qjsonmodel/0.0.2",
        "qmdilib/0.1",
        "qsimpleupdater/0.1",
        "qutepart-cpp/0.1",
        "winui3style/0.4.0",
    )

    def generate(self):
        CMakeDeps(self).generate()
        tc = CMakeToolchain(self)
        # This one sets the platform and toolset of Visual Studio projects, and then
        # CMake refuses to use Ninja (which is what QtCreator uses).
        tc.blocks.remove("generic_system")
        # Do not create CMakeUserPresets.json in the source directory
        tc.user_presets_path = False
        tc.generate()
