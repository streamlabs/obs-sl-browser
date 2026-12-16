#include "SlDualScenesDock.hpp"
#include "SlDualCanvas.hpp"
#include "SlDualToolbar.hpp"

#include <QAbstractItemModel>
#include <QEvent>
#include <QHelpEvent>
#include <QIcon>
#include <QInputDialog>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

static const int linkIconSize = 16;

// Right-click opens the context menu without selecting, so it cannot switch the vertical scene.
// Ignored, not accepted, so the right-click still counts as unhandled when Qt decides to send the context menu event.
class SlDualSceneList : public QListWidget
{
public:
	using QListWidget::QListWidget;

	// Rich text for the row's name, empty for none. Asked on hover so renames from any path are current.
	std::function<QString(const QString &)> tooltipFor;

protected:
	void mousePressEvent(QMouseEvent *event) override
	{
		if (event->button() == Qt::RightButton)
			event->ignore();
		else
			QListWidget::mousePressEvent(event);
	}

	void mouseReleaseEvent(QMouseEvent *event) override
	{
		if (event->button() == Qt::RightButton)
			event->ignore();
		else
			QListWidget::mouseReleaseEvent(event);
	}

	void mouseDoubleClickEvent(QMouseEvent *event) override
	{
		if (event->button() == Qt::RightButton)
			event->ignore();
		else
			QListWidget::mouseDoubleClickEvent(event);
	}

	bool viewportEvent(QEvent *event) override
	{
		if (event->type() != QEvent::ToolTip)
			return QListWidget::viewportEvent(event);

		auto *help = static_cast<QHelpEvent *>(event);
		QListWidgetItem *item = itemAt(help->pos());
		QString text = item && tooltipFor ? tooltipFor(item->data(Qt::UserRole).toString()) : QString();

		if (text.isEmpty())
			QToolTip::hideText();
		else
			QToolTip::showText(help->globalPos(), text, viewport());

		return true;
	}
};

// Two overlapping chain links, or an empty icon of the same size so row text stays aligned.
static QIcon linkIcon(bool linked, const QColor &color, qreal pixelRatio)
{
	QPixmap pixmap(QSize(linkIconSize, linkIconSize) * pixelRatio);
	pixmap.setDevicePixelRatio(pixelRatio);
	pixmap.fill(Qt::transparent);

	if (linked)
	{
		QPainter painter(&pixmap);
		painter.setRenderHint(QPainter::Antialiasing);
		painter.setPen(QPen(color, 1.5));
		painter.setBrush(Qt::NoBrush);
		painter.translate(linkIconSize / 2.0, linkIconSize / 2.0);
		painter.rotate(-45);
		painter.drawRoundedRect(QRectF(-6.5, -2.5, 8, 5), 2.5, 2.5);
		painter.drawRoundedRect(QRectF(-1.5, -2.5, 8, 5), 2.5, 2.5);
	}

	return QIcon(pixmap);
}

SlDualScenesDock::SlDualScenesDock(SlDualController &controller) : QWidget(nullptr), m_controller(controller)
{
	auto *list = new SlDualSceneList(this);
	list->tooltipFor = [this](const QString &name) { return linkTooltip(name); };
	m_list = list;
	m_list->setIconSize(QSize(linkIconSize, linkIconSize));
	m_list->setSelectionMode(QAbstractItemView::SingleSelection);
	m_list->setDragDropMode(QAbstractItemView::InternalMove);
	m_list->setDefaultDropAction(Qt::MoveAction);
	m_list->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
	m_list->setContextMenuPolicy(Qt::CustomContextMenu);

	// Same construction as the main dock toolbars: OBS's own icons, theme classes and OBSDock toolbar chrome.
	m_toolbar = new QToolBar(this);
	m_toolbar->setIconSize(QSize(16, 16));
	m_toolbar->setFloatable(false);
	m_toolbar->setMovable(false);

	m_addAction = slDualToolAction(m_toolbar, ":/res/images/plus.svg", "icon-plus", "Add", "Add scene");
	m_removeAction = slDualToolAction(m_toolbar, ":/res/images/minus.svg", "icon-trash", "Remove", "Remove scene");
	m_toolbar->addSeparator();
	m_upAction = slDualToolAction(m_toolbar, ":/res/images/up.svg", "icon-up", "Move Up", "Move scene up");
	m_downAction = slDualToolAction(m_toolbar, ":/res/images/down.svg", "icon-down", "Move Down", "Move scene down");
	slDualApplyThemeProperties(m_toolbar);

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	layout->addWidget(m_list, 1);
	layout->addWidget(m_toolbar);

	QObject::connect(m_list, &QListWidget::itemSelectionChanged, this, [this]() { onSelectionChanged(); });
	QObject::connect(m_list, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) { onItemEdited(item); });
	QObject::connect(m_list, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) { showContextMenu(pos); });
	QObject::connect(m_list->model(), &QAbstractItemModel::rowsMoved, this, [this]() { onOrderDropped(); });
	QObject::connect(m_addAction, &QAction::triggered, this, [this]() { onAdd(); });
	QObject::connect(m_removeAction, &QAction::triggered, this, [this]() { onRemove(); });
	QObject::connect(m_upAction, &QAction::triggered, this, [this]() { onMove(-1); });
	QObject::connect(m_downAction, &QAction::triggered, this, [this]() { onMove(1); });

	refresh();
}

void SlDualScenesDock::refresh()
{
	m_updating = true;
	m_list->clear();

	SlDualCanvas *canvas = m_controller.canvas.get();
	bool haveCanvas = canvas && canvas->valid();

	if (haveCanvas)
	{
		// config.sceneOrder decides display order; unknown scenes append, stale names drop.
		std::vector<std::string> names = canvas->sceneNames();
		std::vector<std::string> ordered;

		for (const std::string &name : m_controller.config.sceneOrder)
		{
			bool known = std::find(names.begin(), names.end(), name) != names.end();
			bool seen = std::find(ordered.begin(), ordered.end(), name) != ordered.end();

			if (known && !seen)
				ordered.push_back(name);
		}

		for (const std::string &name : names)
		{
			if (std::find(ordered.begin(), ordered.end(), name) == ordered.end())
				ordered.push_back(name);
		}

		m_controller.config.sceneOrder = ordered;
		std::string active = canvas->activeSceneName();

		for (const std::string &name : ordered)
		{
			auto *item = new QListWidgetItem(QString::fromUtf8(name.c_str()), m_list);
			item->setFlags(item->flags() | Qt::ItemIsEditable | Qt::ItemIsDragEnabled);

			// original name, for rename validation
			item->setData(Qt::UserRole, QString::fromUtf8(name.c_str()));

			if (name == active)
				m_list->setCurrentItem(item);
		}
	}

	m_list->setEnabled(haveCanvas);
	m_addAction->setEnabled(haveCanvas);
	m_removeAction->setEnabled(m_list->count() > 1);
	m_upAction->setEnabled(m_list->count() > 1);
	m_downAction->setEnabled(m_list->count() > 1);
	refreshLinkIndicators();
	m_updating = false;
}

void SlDualScenesDock::refreshLinkIndicators()
{
	// dataChanged would reload an open rename editor from the stored text and drop the typed name.
	QSignalBlocker blocker(m_list->model());

	std::vector<std::string> linked;

	for (const SlDualMainSceneLinkInfo &info : m_controller.mainSceneLinkInfo())
		linked.push_back(info.verticalName);

	const qreal pixelRatio = devicePixelRatioF();
	const QColor color = palette().color(QPalette::Text);
	const QIcon linkedIcon = linkIcon(true, color, pixelRatio);
	const QIcon unlinkedIcon = linkIcon(false, color, pixelRatio);

	for (int i = 0; i < m_list->count(); i++)
	{
		QListWidgetItem *item = m_list->item(i);
		std::string name = item->data(Qt::UserRole).toString().toUtf8().constData();
		bool isLinked = std::find(linked.begin(), linked.end(), name) != linked.end();

		item->setIcon(isLinked ? linkedIcon : unlinkedIcon);
	}

	m_list->viewport()->update();
}

void SlDualScenesDock::changeEvent(QEvent *event)
{
	QWidget::changeEvent(event);

	if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
		refreshLinkIndicators();
}

QString SlDualScenesDock::linkTooltip(const QString &verticalName) const
{
	const std::string name = verticalName.toUtf8().constData();
	QStringList mains;

	for (const SlDualMainSceneLinkInfo &info : m_controller.mainSceneLinkInfo())
	{
		if (info.verticalName == name)
			mains << QString::fromUtf8(info.mainName.c_str()).toHtmlEscaped();
	}

	if (mains.isEmpty())
		return QString();

	return "<p>Linked to:<br>" + mains.join("<br>") + "</p>";
}

void SlDualScenesDock::onSelectionChanged()
{
	if (m_updating)
		return;

	QListWidgetItem *item = m_list->currentItem();

	if (!item)
		return;

	std::string name = item->text().toUtf8().constData();
	SlDualCanvas *canvas = m_controller.canvas.get();

	if (canvas && name != canvas->activeSceneName())
		m_controller.sceneSelectByUser(name);
}

void SlDualScenesDock::onItemEdited(QListWidgetItem *item)
{
	if (m_updating || !item)
		return;

	QString oldName = item->data(Qt::UserRole).toString();
	QString newName = item->text().trimmed();

	if (newName == oldName)
		return;

	if (!newName.isEmpty() && m_controller.sceneRename(oldName.toUtf8().constData(), newName.toUtf8().constData()))
		return;

	if (!newName.isEmpty())
		QMessageBox::information(this, "Rename Scene", "A scene with that name already exists on this canvas.");
	refresh();
}

// "Scene N" like OBS's Add Scene dialog, also skipping main scene names so link menus stay unambiguous.
static QString defaultSceneName(const SlDualCanvas *canvas)
{
	for (int i = 1;; i++)
	{
		QString name = QString("Scene %1").arg(i);
		std::string utf8 = name.toUtf8().constData();
		obs_source_t *main = obs_get_source_by_name(utf8.c_str());
		bool taken = main || (canvas && !canvas->sceneUuid(utf8).empty());

		obs_source_release(main);

		if (!taken)
			return name;
	}
}

void SlDualScenesDock::onAdd()
{
	bool ok = false;
	QString name = QInputDialog::getText(this, "Add Scene", "Scene name:", QLineEdit::Normal, defaultSceneName(m_controller.canvas.get()), &ok);
	name = name.trimmed();

	if (!ok || name.isEmpty())
		return;

	if (!m_controller.sceneCreate(name.toUtf8().constData()))
		QMessageBox::information(this, "Add Scene", "A scene with that name already exists on this canvas.");
}

void SlDualScenesDock::onRemove()
{
	SlDualCanvas *canvas = m_controller.canvas.get();

	if (!canvas)
		return;

	QString name = QString::fromUtf8(canvas->activeSceneName().c_str());

	if (QMessageBox::question(this, "Remove Scene", QString("Remove scene '%1' and its items?").arg(name)) != QMessageBox::Yes)
		return;

	m_controller.sceneRemoveActive();
}

void SlDualScenesDock::onMove(int direction)
{
	int row = m_list->currentRow();
	int target = row + direction;

	if (row < 0 || target < 0 || target >= m_list->count())
		return;

	m_updating = true;
	QListWidgetItem *item = m_list->takeItem(row);
	m_list->insertItem(target, item);
	m_list->setCurrentItem(item);
	m_updating = false;

	persistOrder();
}

void SlDualScenesDock::onOrderDropped()
{
	if (m_updating)
		return;

	persistOrder();
}

void SlDualScenesDock::showContextMenu(const QPoint &pos)
{
	QMenu menu(this);
	menu.addAction("Add Scene", [this]() { onAdd(); });

	SlDualCanvas *canvas = m_controller.canvas.get();
	QListWidgetItem *clicked = m_list->itemAt(pos);

	// Right-click never selects, so the actions are bound to the clicked row by UUID, not to the current item.
	if (clicked && canvas && canvas->valid())
	{
		const QString clickedName = clicked->data(Qt::UserRole).toString();
		const std::string verticalUuid = canvas->sceneUuid(clickedName.toUtf8().constData());

		menu.addSeparator();
		menu.addAction("Rename", [this, verticalUuid]() { renameScene(verticalUuid); });

		QAction *remove = menu.addAction("Remove", [this, verticalUuid]() { removeScene(verticalUuid); });
		remove->setEnabled(m_list->count() > 1);

		menu.addSeparator();
		QMenu *links = menu.addMenu("Linked to");
		links->setToolTipsVisible(true);

		const std::vector<SlDualMainSceneLinkInfo> mains = m_controller.mainSceneLinkInfo();

		if (mains.empty())
			links->addAction("No main scenes")->setEnabled(false);

		for (const SlDualMainSceneLinkInfo &info : mains)
		{
			QString text = QString::fromUtf8(info.mainName.c_str());
			QAction *action = links->addAction(text.replace("&", "&&"));
			bool linkedHere = info.verticalName == clickedName.toUtf8().constData();

			action->setCheckable(true);
			action->setChecked(linkedHere);

			if (!linkedHere && !info.verticalName.empty())
			{
				QString other = QString::fromUtf8(info.verticalName.c_str()).toHtmlEscaped();
				action->setToolTip(QString("<p>Linked to '%1'. Checking moves the link here.</p>").arg(other));
			}

			QObject::connect(action, &QAction::triggered, this, [this, mainUuid = info.mainUuid, verticalUuid](bool checked) { setLinkFromMenu(mainUuid, verticalUuid, checked); });
		}
	}

	menu.exec(m_list->mapToGlobal(pos));
}

void SlDualScenesDock::renameScene(const std::string &verticalUuid)
{
	SlDualCanvas *canvas = m_controller.canvas.get();
	QString name = QString::fromUtf8(canvas ? canvas->sceneNameByUuid(verticalUuid).c_str() : "");

	for (int i = 0; i < m_list->count() && !name.isEmpty(); i++)
	{
		if (m_list->item(i)->data(Qt::UserRole).toString() == name)
		{
			m_list->editItem(m_list->item(i));
			return;
		}
	}
}

void SlDualScenesDock::removeScene(const std::string &verticalUuid)
{
	SlDualCanvas *canvas = m_controller.canvas.get();
	std::string name = canvas ? canvas->sceneNameByUuid(verticalUuid) : std::string();

	if (name.empty())
		return;

	if (QMessageBox::question(this, "Remove Scene", QString("Remove scene '%1' and its items?").arg(QString::fromUtf8(name.c_str()))) != QMessageBox::Yes)
		return;

	// The scene may have been renamed or removed while the dialog was open.
	canvas = m_controller.canvas.get();
	name = canvas ? canvas->sceneNameByUuid(verticalUuid) : std::string();

	if (!name.empty())
		m_controller.sceneRemove(name);
}

void SlDualScenesDock::setLinkFromMenu(const std::string &mainUuid, const std::string &verticalUuid, bool linked)
{
	SlDualCanvas *canvas = m_controller.canvas.get();
	const std::string verticalName = canvas ? canvas->sceneNameByUuid(verticalUuid) : std::string();
	std::string mainName;

	if (obs_source_t *main = obs_get_source_by_uuid(mainUuid.c_str()))
	{
		const char *name = obs_source_get_name(main);
		mainName = name ? name : "";
		obs_source_release(main);
	}

	if (mainName.empty() || verticalName.empty())
	{
		blog(LOG_INFO, SL_DUAL_LOG_PREFIX "scene link menu action ignored: the scene no longer exists");
		return;
	}

	if (linked)
	{
		m_controller.setSceneLink(mainName, verticalName);
		return;
	}

	// Something else may have moved the link while the menu was open.
	auto link = m_controller.config.sceneLinks.find(mainUuid);

	if (link != m_controller.config.sceneLinks.end() && link->second == verticalUuid)
		m_controller.setSceneLink(mainName, "");
}

std::vector<std::string> SlDualScenesDock::displayedNames() const
{
	std::vector<std::string> names;

	for (int i = 0; i < m_list->count(); i++)
		names.push_back(m_list->item(i)->text().toUtf8().constData());

	return names;
}

void SlDualScenesDock::persistOrder()
{
	m_controller.config.sceneOrder = displayedNames();
	obs_frontend_save();
}
