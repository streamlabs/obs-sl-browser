#pragma once

#include <QDockWidget>
#include <QEvent>

class SlDockEventFilter : public QObject
{
public:
	// sizingOnly leaves close/show visibility handling to the dock's owner.
	explicit SlDockEventFilter(QDockWidget *parent, bool sizingOnly = false);

	// A docked QDockWidget ignores resize(), and QMainWindow::resizeDocks skips hidden docks,
	// so a size requested while hidden is kept on the dock and applied once it is shown.
	static void requestSize(QDockWidget *dock, int width, int height);

protected:
	bool eventFilter(QObject *obj, QEvent *event) override;

	QDockWidget *m_parent;
	bool m_sizingOnly;
};
