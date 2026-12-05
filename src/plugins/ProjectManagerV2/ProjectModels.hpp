#pragma once

/**
 * \file ProjectModels.hpp
 * \brief Project manager models
 * \author Diego Iastrubni (diegoiast@gmail.com)
 * \see PluginManager
 */

// SPDX-License-Identifier: MIT

#include <QAbstractListModel>

#include "ProjectDefinition.hpp"

namespace ProjectManagerV2 {

// This owns all the projects in the project plugin
class ProjectDefinitionModel : public QAbstractListModel {
    QList<ProjectDefinition> projects;

  public:
    explicit ProjectDefinitionModel(QObject *parent = nullptr);

    void addProject(ProjectDefinition project);
    void removeProject(int row);
    const ProjectDefinition &getProject(int row) const;

    virtual int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    virtual QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
};

// This just shows/references the task from the project list
class ProjectsTasksModel : public QAbstractListModel {
    ProjectDefinitionModel &projects;
    QPersistentModelIndex currentProjectIndex;

  public:
    explicit ProjectsTasksModel(ProjectDefinitionModel &projects, QObject *parent = nullptr);

    void setProject(const QModelIndex &projectIndex);
    void clearProject();
    const TaskInfo &getTask(int i) const;

    virtual int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    virtual QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
};

// This just shows/references the task from the project list
class ProjectsBinariesModel : public QAbstractListModel {
    ProjectDefinitionModel &projects;
    QPersistentModelIndex currentProjectIndex;

  public:
    explicit ProjectsBinariesModel(ProjectDefinitionModel &projects, QObject *parent = nullptr);

    void setProject(const QModelIndex &projectIndex);
    void clearProject();
    const ExecutableInfo &getExecutable(int i) const;

    virtual int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    virtual QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
};

} // namespace ProjectManagerV2