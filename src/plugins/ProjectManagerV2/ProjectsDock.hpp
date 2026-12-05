/**
 * \file ProjectsDock.hpp
 * \brief Projects dock
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QWidget>
#include <optional>

class QAbstractItemModel;
class QComboBox;

class FilesList;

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
    void projectSelected(const ProjectDefinition *project);

  private:
    ProjectDefinitionModel &projectsModel;
    QComboBox *projectsCombo = nullptr;
    QComboBox *tasksCombo = nullptr;
    QComboBox *binariesCombo = nullptr;
    ProjectsTasksModel *tasksModel = nullptr;
    ProjectsBinariesModel *binariesModel = nullptr;
    FilesList *filesList = nullptr; 
};

} // namespace ProjectManagerV2