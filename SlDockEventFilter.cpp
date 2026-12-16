#include "SlDockEventFilter.h"

#include <QMainWindow>
#include <QSize>
#include <QTimer>

static const char *PENDING_SIZE_PROPERTY = "slPendingSize";
static const char *FILTER_INSTALLED_PROPERTY = "slDockFilterInstalled";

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

SlDockEventFilter::SlDockEventFilter(QDockWidget *parent, bool sizingOnly) : QObject(parent), m_parent(parent), m_sizingOnly(sizingOnly)
{
	parent->setProperty(FILTER_INSTALLED_PROPERTY, true);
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

	// Docks we did not create (OBS built-ins) have no filter yet; give them one that only handles sizing.
	if (!dock->property(FILTER_INSTALLED_PROPERTY).toBool())
		dock->installEventFilter(new SlDockEventFilter(dock, true));
}

bool SlDockEventFilter::eventFilter(QObject *obj, QEvent *event) /*override*/
{
	if (event->type() == QEvent::Close && !m_sizingOnly)
	{
		event->ignore();
		m_parent->setHidden(true);
		return true;
	}
	else if (event->type() == QEvent::Show)
	{
		if (!m_sizingOnly)
			m_parent->setHidden(false);

		if (m_parent->property(PENDING_SIZE_PROPERTY).isValid())
		{
			// The main window lays the dock out after this event, so a size applied now would be overwritten.
			QTimer::singleShot(0, m_parent, [dock = m_parent]() {
				const QVariant pending = dock->property(PENDING_SIZE_PROPERTY);

				// Hidden again before this ran: resizeDocks would skip it, so keep the size for the next show.
				if (!pending.isValid() || (!dock->isFloating() && !dock->isVisible()))
					return;

				dock->setProperty(PENDING_SIZE_PROPERTY, QVariant());
				applySize(dock, pending.toSize());
			});
		}
	}

	return QObject::eventFilter(obj, event);
}
