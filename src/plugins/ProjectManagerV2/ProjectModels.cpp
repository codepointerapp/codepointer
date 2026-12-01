/**
 * \file ProjectManagerModels.cpp
 * \brief Project manager models
 * \author Diego Iastrubni (diegoiast@gmail.com)
 * \see PluginManager
 */

// SPDX-License-Identifier: MIT

#include <QDir>

#include "ProjectDefinition.hpp"
#include "ProjectModels.hpp"

void ProjectDefinitionModel::addProject(std::shared_ptr<ProjectDefinition> project) {
    projects.append(project);
}

void ProjectDefinitionModel::removeConfig(std::shared_ptr<ProjectDefinition> project) {
    auto i = projects.indexOf(project);
    if (i >= 0) {
        projects.remove(i);
    }
}

QVariant ProjectDefinitionModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) {
        return {};
    }

    auto project = projects[index.row()];
    switch (role) {
    case Qt::DisplayRole:
        return project->name;
    case Qt::ToolTipRole:
        return QDir::toNativeSeparators(project->sourceDir);
    default:
        break;
    }
    return {};
}

std::shared_ptr<ProjectDefinition> ProjectDefinitionModel::getProject(int i) {
    if (i < 0) {
        return {};
    }
    if (i >= projects.size()) {
        return {};
    }
    return projects[i];
}

int ProjectsTasksModel::rowCount(const QModelIndex &) const {
    if (!project) {
        return 0;
    }
    return project->tasksInfo.size();
}

QVariant ProjectsTasksModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) {
        return {};
    }

    if (index.row() >= project->tasksInfo.size()) {
        return {};
    }

    switch (role) {
    case Qt::DisplayRole:
        return project->tasksInfo[index.row()].name;
    case Qt::ToolTipRole:
        return project->tasksInfo[index.row()].tooltip;
    default:
        break;
    }
    return {};
}

void ProjectsTasksModel::setProject(std::shared_ptr<ProjectDefinition> p) { project = p; }
