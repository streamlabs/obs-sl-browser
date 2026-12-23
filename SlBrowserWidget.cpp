#include "SlBrowserWidget.h"
#include "SlBrowser.h"

#include <QDialog>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QVBoxLayout>
#include <include/base/cef_callback.h>
#include <include/wrapper/cef_closure_task.h>
#include <iostream>

SlBrowserWidget::SlBrowserWidget()
{
	setAttribute(Qt::WA_PaintOnScreen);
	setAttribute(Qt::WA_StaticContents);
	setAttribute(Qt::WA_NoSystemBackground);
	setAttribute(Qt::WA_OpaquePaintEvent);
	setAttribute(Qt::WA_DontCreateNativeAncestors);
	setAttribute(Qt::WA_NativeWindow);

	setFocusPolicy(Qt::ClickFocus);

	setWindowIcon(QIcon(QCoreApplication::applicationDirPath() + "/streamlabs-app-icon.png"));
}

void SlBrowserWidget::closeEvent(QCloseEvent *event) /*override*/
{
	event->ignore();

	if (SlBrowser::instance().m_allowHideBrowser)
		setHidden(true);

	SlBrowser::instance().saveHiddenState(isHidden());
}

void SlBrowserWidget::resizeEvent(QResizeEvent *event) /*override*/
{
	QWidget::resizeEvent(event);

	QSize pixelSize = size() * devicePixelRatioF();
	CefPostTask(TID_UI, base::BindOnce([](int width, int height) {
		auto browser = SlBrowser::instance().m_browser;
		if (!browser)
			return;
		CefWindowHandle handle = browser->GetHost()->GetWindowHandle();
		if (!handle)
			return;
		::SetWindowPos(handle, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOOWNERZORDER | SWP_NOZORDER);
		::SendMessage(handle, WM_SIZE, 0, MAKELPARAM(width, height));
	}, pixelSize.width(), pixelSize.height()));
}

void SlBrowserWidget::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
}

QPaintEngine *SlBrowserWidget::paintEngine() const
{
	return nullptr;
}
