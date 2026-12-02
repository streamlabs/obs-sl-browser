#include "SlDockEventFilter.h"

#include <QMainWindow>
#include <QSize>
#include <QTimer>

static const char *PENDING_SIZE_PROPERTY = "slPendingSize";

static void applySize(QDockWidget *dock, const QSize &size)
{
	auto *mainWindow = qobject_cast<QMainWindow *>(dock->parentWidget());

	if (dock->isFloating() || !mainWindow)
	{
		dock->resize(size);
		return;
	}

	mainWindow->resizeDocks({dock}, {size.width()}, Qt::Horizontal);

	if (size.height() > 0)
		mainWindow->resizeDocks({dock}, {size.height()}, Qt::Vertical);
}

/*static*/
void SlDockEventFilter::requestSize(QDockWidget *dock, int width, int height)
{
	const QSize size(width, height);

	if (dock->isFloating() || dock->isVisible())
	{
		dock->setProperty(PENDING_SIZE_PROPERTY, QVariant());
		applySize(dock, size);
		return;
	}

	dock->setProperty(PENDING_SIZE_PROPERTY, size);
}

bool SlDockEventFilter::eventFilter(QObject *obj, QEvent *event) /*override*/
{
	if (event->type() == QEvent::Close)
	{
		event->ignore();
		m_parent->setHidden(true);
		return true;
	}
	else if (event->type() == QEvent::Show)
	{
		m_parent->setHidden(false);

		if (m_parent->property(PENDING_SIZE_PROPERTY).isValid())
		{
			// The main window lays the dock out after this event, so a size applied now would be overwritten.
			QTimer::singleShot(0, m_parent, [dock = m_parent]() {
				const QVariant pending = dock->property(PENDING_SIZE_PROPERTY);

				if (!pending.isValid())
					return;

				dock->setProperty(PENDING_SIZE_PROPERTY, QVariant());
				applySize(dock, pending.toSize());
			});
		}
	}

	return QObject::eventFilter(obj, event);
}
