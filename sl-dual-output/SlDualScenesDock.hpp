#pragma once

// Module-internal.
// Scenes dock for the dual canvas: standalone list of canvas scenes, selection drives the active scene
// and moves main to its first linked scene.
// Add/remove/rename plus user-defined display order (drag or buttons), persisted with the scene collection.
// The context menu acts on the clicked row without selecting it and edits that scene's main scene links.

#include "SlDualController.hpp"

#include <QString>
#include <QWidget>

#include <string>
#include <vector>

class QAction;
class QEvent;
class QListWidget;
class QListWidgetItem;
class QToolBar;

class SlDualScenesDock : public QWidget
{
public:
	explicit SlDualScenesDock(SlDualController &controller);

	// Rebuilds the list from the canvas and config.sceneOrder; highlights the active scene.
	void refresh();

	// Updates only the link icons, so an open inline editor survives.
	void refreshLinkIndicators();

protected:
	void changeEvent(QEvent *event) override;

private:
	void onSelectionChanged();
	void onItemEdited(QListWidgetItem *item);
	void onAdd();
	void onRemove();
	void onMove(int direction);
	void onOrderDropped();
	void showContextMenu(const QPoint &pos);

	// The scene is identified by vertical scene UUID: the list is rebuilt while a menu is open.
	void renameScene(const std::string &verticalUuid);
	void removeScene(const std::string &verticalUuid);
	void setLinkFromMenu(const std::string &mainUuid, const std::string &verticalUuid, bool linked);
	QString linkTooltip(const QString &verticalName) const;

	std::vector<std::string> displayedNames() const;
	void persistOrder();

	SlDualController &m_controller;
	QListWidget *m_list = nullptr;
	QToolBar *m_toolbar = nullptr;
	QAction *m_addAction = nullptr;
	QAction *m_removeAction = nullptr;
	QAction *m_upAction = nullptr;
	QAction *m_downAction = nullptr;
	bool m_updating = false;
};
