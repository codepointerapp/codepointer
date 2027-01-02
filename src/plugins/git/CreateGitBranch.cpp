#include "CreateGitBranch.hpp"
#include "plugins/git/GitPlugin.hpp"
#include "ui_CreateGitBranch.h"

#include <QAbstractButton>
#include <QLineEdit>
#include <QStyle>

// Tint the background with red, so the error color follows light and dark palettes
auto static errorBackground(const QColor &base) -> QColor {
    constexpr auto redAmount = 0.35f;
    constexpr auto baseAmount = 1.0f - redAmount;
    return QColor::fromRgbF(base.redF() * baseAmount + redAmount, base.greenF() * baseAmount,
                            base.blueF() * baseAmount);
}

CreateGitBranch::CreateGitBranch(QWidget *parent, GitPlugin *p)
    : QDialog(parent), ui(new Ui::CreateGitBranch) {
    ui->setupUi(this);
    this->plugin = p;
    findLocalBranches();
    connect(ui->branchNameEdit, &QLineEdit::textEdited, this, &CreateGitBranch::verifyBranchName);
    connect(ui->createAndCheckoutButton, &QAbstractButton::clicked, this,
            &CreateGitBranch::createBranchAndCheckout);
    connect(ui->createBranchButton, &QAbstractButton::clicked, this,
            &CreateGitBranch::createBranch);
}

CreateGitBranch::~CreateGitBranch() { delete ui; }

void CreateGitBranch::changeEvent(QEvent *e) {
    QDialog::changeEvent(e);
    switch (e->type()) {
    case QEvent::LanguageChange:
        ui->retranslateUi(this);
        break;
    default:
        break;
    }
}

void CreateGitBranch::verifyBranchName(const QString &newText) {
    auto p = palette();
    if (this->availableBranches.contains(newText)) {
        p.setColor(QPalette::Base, errorBackground(p.color(QPalette::Base)));
        ui->createAndCheckoutButton->setEnabled(false);
        ui->createBranchButton->setEnabled(false);
    } else {
        p.setColor(QPalette::Base, style()->standardPalette().base().color());
        ui->createAndCheckoutButton->setEnabled(true);
        ui->createBranchButton->setEnabled(true);
    }
    ui->branchNameEdit->setPalette(p);
}

void CreateGitBranch::findLocalBranches() {
    plugin->runGit({"branch"}).then(this, [this](const std::tuple<QString, int> &res) {
        auto [output, exitCode] = res;
        if (output.isEmpty()) {
            return;
        }
        this->availableBranches.clear();
        for (auto &line : output.split('\n', Qt::SkipEmptyParts)) {
            auto branchName = line.trimmed();
            if (branchName.startsWith("* ")) {
                branchName.remove(0, 2);
            }
            this->availableBranches.append(branchName.trimmed());
        }
        qDebug() << "Available branches =" << this->availableBranches;
    });
}

void CreateGitBranch::createBranch() {
    ui->gitLogMessage->clear();
    createBranchImplementation(ui->branchNameEdit->text(), false);
}

void CreateGitBranch::createBranchAndCheckout() {
    ui->gitLogMessage->clear();
    createBranchImplementation(ui->branchNameEdit->text(), true);
}

void CreateGitBranch::createBranchImplementation(const QString &branchName, bool checkout) {
    QStringList args;
    if (checkout) {
        args = {"checkout", "-b", branchName};
    } else {
        args = {"branch", branchName};
    }
    plugin->runGit(args).then(this, [this](const std::tuple<QString, int> &res) {
        auto [gitOutput, exitCode] = res;
        if (gitOutput.isEmpty() && exitCode == 0) {
            ui->gitLogMessage->clear();
            accept();
        } else {
            ui->gitLogMessage->setText(gitOutput);
        }
    });
}
