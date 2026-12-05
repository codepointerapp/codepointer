/**
 * \file ProjectsDock.hpp
 * \brief Projects dock
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QWidget>

class QAbstractItemModel;
class QComboBox;

namespace ProjectManagerV2 {

struct ProjectDefinition;

class ProjectDefinitionModel;
class ProjectsTasksModel;
class ProjectsBinariesModel;

class Dock : public QWidget {
    Q_OBJECT
  public:
    Dock(ProjectDefinitionModel &projectsModel, QWidget *parent);
    void selectProject(int index);

  signals:
    void newProjectRequested();
    void projectRemovalRequested(int index);
    void projectSelected(int index);

  private:
    ProjectDefinitionModel &projectsModel;
    QComboBox *projectsCombo = nullptr;
    QComboBox *tasksCombo = nullptr;
    QComboBox *binariesCombo = nullptr;
    ProjectsTasksModel *tasksModel = nullptr;
    ProjectsBinariesModel *binariesModel = nullptr;
};

} // namespace ProjectManagerV2