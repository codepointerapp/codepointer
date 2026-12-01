#pragma once

/**
 * \file ProjectModels.hpp
 * \brief Project manager models
 * \author Diego Iastrubni (diegoiast@gmail.com)
 * \see PluginManager
 */

// SPDX-License-Identifier: MIT

#include <QAbstractListModel>
#include <memory>

class ProjectDefinition;

class ProjectDefinitionModel : public QAbstractListModel {
    QList<std::shared_ptr<ProjectDefinition>> projects;

  public:
    void addProject(std::shared_ptr<ProjectDefinition> project);
    void removeConfig(std::shared_ptr<ProjectDefinition> project);
    virtual int rowCount(const QModelIndex &) const override { return projects.count(); }
    virtual QVariant data(const QModelIndex &index, int role) const override;

    std::shared_ptr<ProjectDefinition> getProject(int i);
};

class ProjectsTasksModel : public QAbstractListModel {
  public:
    virtual int rowCount(const QModelIndex &) const override;
    virtual QVariant data(const QModelIndex &index, int role) const override;

    void setProject(std::shared_ptr<ProjectDefinition> p);
    std::shared_ptr<ProjectDefinition> getProject() const { return project; };

  private:
    std::shared_ptr<ProjectDefinition> project;
};
