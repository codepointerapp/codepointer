/**
 * \file ProjectDock.cpp
 * \brief Project definition
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include "ProjectsDock.hpp"
#include "ProjectModels.hpp"
#include "widgets/FilesList.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListView>
#include <QToolButton>
#include <QVBoxLayout>

namespace ProjectManagerV2 {

Dock::Dock(ProjectDefinitionModel &projectsModel, QWidget *parent)
    : QWidget(parent), projectsModel(projectsModel) {
    // TODO maybe port to a box layout?
    auto vl = new QVBoxLayout(this);
    vl->setContentsMargins(0, 0, 0, 0);
    vl->setSpacing(0);
    setLayout(vl);

    {
        auto hl = new QHBoxLayout(this);
        auto addProject = new QToolButton(this);
        auto delProject = new QToolButton(this);
        this->projectsCombo = new QComboBox(this);
        this->projectsCombo->setModel(&this->projectsModel);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(0);
        hl->addWidget(projectsCombo);
        hl->addWidget(addProject);
        hl->addWidget(delProject);
        vl->addWidget(new QLabel(tr("Current project")));
        vl->addLayout(hl);

        connect(addProject, &QAbstractButton::clicked, addProject,
                [this]() { emit newProjectRequested(); });
        connect(delProject, &QAbstractButton::clicked, delProject,
                [this]() { emit projectRemovalRequested(projectsCombo->currentIndex()); });

        addProject->setAutoRaise(true);
        addProject->setObjectName("addProjectToolButton");
        addProject->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::ListAdd));

        addProject->setToolTip(tr("Load a new project"));
        delProject->setAutoRaise(true);
        delProject->setObjectName("delProjectToolButton");
        delProject->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::ListRemove));
        delProject->setToolTip(tr("Unload the current project"));
    }

    {
        auto hl = new QHBoxLayout(this);
        auto configureTasks = new QToolButton(this);
        auto delBuildDir = new QToolButton(this);
        this->tasksCombo = new QComboBox(this);
        this->tasksModel = new ProjectsTasksModel(this->projectsModel, this);
        this->tasksCombo->setModel(this->tasksModel);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(0);
        hl->addWidget(tasksCombo);
        hl->addWidget(configureTasks);
        hl->addWidget(delBuildDir);
        vl->addWidget(new QLabel(tr("Current task")));
        vl->addLayout(hl);

        configureTasks->setAutoRaise(true);
        configureTasks->setObjectName("configureTasksToolButton");
        configureTasks->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::DocumentOpen));
        configureTasks->setToolTip(tr("Configure tasks for this project"));
        delBuildDir->setAutoRaise(true);
        delBuildDir->setObjectName("delBuildDirToolButton");
        delBuildDir->setIcon(QIcon::fromTheme(QString::fromUtf8("edit-delete")));
        delBuildDir->setToolTip(tr("Delete build dir"));
    }

    connect(projectsCombo, &QComboBox::currentIndexChanged, projectsCombo, [this](int index) {
        if (index < 0 || index >= this->projectsModel.rowCount(QModelIndex())) {
            tasksModel->clearProject();
            emit projectSelected(nullptr);
            return;
        }

        const auto projectIndex = this->projectsModel.index(index, 0);
        const auto &project = this->projectsModel.getProject(index);
        
        tasksModel->setProject(projectIndex);
        binariesModel->setProject(projectIndex);
        filesList->setDir(project.sourceDir);
        emit projectSelected(&project);
    });

    {
        auto hl = new QHBoxLayout(this);
        auto reload = new QToolButton(this);

        this->binariesModel = new ProjectsBinariesModel(this->projectsModel, this);
        this->binariesCombo = new QComboBox(this);
        this->binariesCombo->setModel(this->binariesModel);

        reload->setIcon(QIcon::fromTheme("view-refresh"));
        reload->setAutoRaise(true);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(0);

        hl->addWidget(binariesCombo);
        hl->addWidget(reload);
        vl->addWidget(new QLabel("Curreny binary"));
        vl->addLayout(hl);
    }

    {
        this->filesList = new FilesList(this);
        // FIXME: load from config file
        this->filesList->setExcludeList(".git;.vscode;.vs;cbuild;dist;out;build");
        vl->addWidget(filesList);
    }

    {
        auto hl = new QHBoxLayout(this);
        auto kitsCombo = new QComboBox(this);
        auto menu = new QToolButton(this);

        menu->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::DocumentProperties));
        hl->addWidget(new QLabel("Kits"));
        hl->addWidget(menu);

        vl->addLayout(hl);
        vl->addWidget(kitsCombo);
    }
}

void Dock::selectProject(int index) {
    if (index < 0 || index >= projectsModel.rowCount(QModelIndex())) {
        projectsCombo->setCurrentIndex(-1);
        return;
    }
    projectsCombo->setCurrentIndex(index);
}

} // namespace ProjectManagerV2