/**
 * \file ProjectManagerModels.cpp
 * \brief Project manager models
 * \author Diego Iastrubni (diegoiast@gmail.com)
 * \see PluginManager
 */

// SPDX-License-Identifier: MIT

#include <QDir>
#include <QList>

#include "ProjectDefinition.hpp"
#include "ProjectModels.hpp"

namespace ProjectManagerV2 {

namespace {
const ProjectDefinition kEmptyProject;
const TaskInfo kEmptyTask;
const ExecutableInfo kEmptyExecutable;

bool isValidCurrentProject(const ProjectDefinitionModel &projects,
                           const QPersistentModelIndex &projectIndex) {
    return projectIndex.isValid() && projectIndex.model() == &projects && projectIndex.row() >= 0 &&
           projectIndex.row() < projects.rowCount(QModelIndex());
}
} // namespace

ProjectDefinitionModel::ProjectDefinitionModel(QObject *parent) : QAbstractListModel(parent) {}

void ProjectDefinitionModel::addProject(ProjectDefinition project) {
    const int row = projects.size();
    beginInsertRows(QModelIndex(), row, row);
    projects.push_back(std::move(project));
    endInsertRows();
}

void ProjectDefinitionModel::removeProject(int row) {
    if (row < 0 || row >= projects.size()) {
        return;
    }
    beginRemoveRows(QModelIndex(), row, row);
    projects.removeAt(row);
    endRemoveRows();
}

int ProjectDefinitionModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return projects.size();
}

QVariant ProjectDefinitionModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.parent().isValid() || index.row() < 0 ||
        index.row() >= projects.size()) {
        return {};
    }

    const auto &project = projects.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
        return project.name;
    case Qt::ToolTipRole:
        return QDir::toNativeSeparators(project.sourceDir);
    default:
        return {};
    }
}

const ProjectDefinition &ProjectDefinitionModel::getProject(int row) const {
    if (row < 0 || row >= projects.size()) {
        return kEmptyProject;
    }
    return projects.at(row);
}

ProjectsTasksModel::ProjectsTasksModel(ProjectDefinitionModel &projects, QObject *parent)
    : QAbstractListModel(parent), projects(projects) {}

void ProjectsTasksModel::setProject(const QModelIndex &projectIndex) {
    beginResetModel();
    currentProjectIndex = projectIndex;
    endResetModel();
}

void ProjectsTasksModel::clearProject() { setProject(QModelIndex()); }

const TaskInfo &ProjectsTasksModel::getTask(int i) const {
    if (!isValidCurrentProject(projects, currentProjectIndex)) {
        return kEmptyTask;
    }

    const auto &project = projects.getProject(currentProjectIndex.row());
    if (i < 0 || i >= project.tasksInfo.size()) {
        return kEmptyTask;
    }
    return project.tasksInfo.at(i);
}

int ProjectsTasksModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid() || !isValidCurrentProject(projects, currentProjectIndex)) {
        return 0;
    }

    const auto &project = projects.getProject(currentProjectIndex.row());
    return project.tasksInfo.size();
}

QVariant ProjectsTasksModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || !isValidCurrentProject(projects, currentProjectIndex)) {
        return {};
    }

    const auto &project = projects.getProject(currentProjectIndex.row());
    if (index.row() < 0 || index.row() >= project.tasksInfo.size()) {
        return {};
    }

    const auto &task = project.tasksInfo.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
        return task.name;
    case Qt::ToolTipRole:
        return task.getTooltip();
    default:
        return {};
    }
}

ProjectsBinariesModel::ProjectsBinariesModel(ProjectDefinitionModel &projects, QObject *parent)
    : QAbstractListModel(parent), projects(projects) {
    //  todo
}

void ProjectsBinariesModel::setProject(const QModelIndex &projectIndex) {
    beginResetModel();
    currentProjectIndex = projectIndex;
    endResetModel();
}

void ProjectsBinariesModel::clearProject() { setProject(QModelIndex()); }

const ExecutableInfo &ProjectsBinariesModel::getExecutable(int i) const {
    if (!isValidCurrentProject(projects, currentProjectIndex)) {
        return kEmptyExecutable;
    }

    const auto &project = projects.getProject(currentProjectIndex.row());
    if (i < 0 || i >= project.tasksInfo.size()) {
        return kEmptyExecutable;
    }
    return project.executables.at(i);
}

int ProjectsBinariesModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid() || !isValidCurrentProject(projects, currentProjectIndex)) {
        return 0;
    }
    const auto &project = projects.getProject(currentProjectIndex.row());
    return project.executables.size();
}

QVariant ProjectsBinariesModel::data(const QModelIndex &index, int role) const {

    if (!index.isValid() || !isValidCurrentProject(projects, currentProjectIndex)) {
        return {};
    }

    const auto &project = projects.getProject(currentProjectIndex.row());
    if (index.row() < 0 || index.row() >= project.tasksInfo.size()) {
        return {};
    }

    const auto &executable = project.executables.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
        return executable.name;
    case Qt::ToolTipRole:
        return executable.name;
    default:
        return {};
    }
}

} // namespace ProjectManagerV2