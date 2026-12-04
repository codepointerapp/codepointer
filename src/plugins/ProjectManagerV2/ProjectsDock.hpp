/**
 * \file ProjectsDock.hpp
 * \brief Projects dock
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QWidget>

class QAbstractItemModel;
class QComboBox;

struct ProjectDefinition;
class ProjectDefinitionModel;
class ProjectsTasksModel;

class ProjectsDock : public QWidget {
    Q_OBJECT
  public:
    ProjectsDock(ProjectDefinitionModel &projectsModel, QWidget *parent);
    void selectProject(int index);

  signals:
    void newProjectRequested();
    void projectRemovalRequested(int index);
    void projectSelected(int index);

  private:
    ProjectDefinitionModel &projectsModel;
    QComboBox *projectsCombo = nullptr;
    QComboBox *tasksCombo = nullptr;
    ProjectsTasksModel *tasksModel = nullptr;
};
