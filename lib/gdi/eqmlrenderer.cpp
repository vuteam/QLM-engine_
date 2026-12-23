#include <lib/gdi/eqmlrenderer.h>

#include <lib/gdi/gmaindc.h>
#include <lib/gdi/gpixmap.h>
#include <lib/gdi/grc.h>
#include <lib/gdi/erect.h>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFramebufferObjectFormat>
#include <QOpenGLFunctions>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QSurfaceFormat>
#include <QStringList>
#include <QUrl>
#include <QDebug>

#include <algorithm>
#include <cstring>

namespace
{
QGuiApplication *s_qtApplication = nullptr;

bool ensureQtApplication(QString &error)
{
	qunsetenv("QT_QUICK_BACKEND");
	QCoreApplication *existing = QCoreApplication::instance();
	if (existing)
	{
		QGuiApplication *gui = qobject_cast<QGuiApplication *>(existing);
		if (!gui)
		{
			error = QStringLiteral("A non-GUI QCoreApplication already exists in Enigma2.");
			return false;
		}
		s_qtApplication = gui;
		return true;
	}

	/* Match the EGLFS configuration already verified on the Qviart Dual 4K. */
	if (qgetenv("QT_QPA_PLATFORM").isEmpty())
		qputenv("QT_QPA_PLATFORM", QByteArray("eglfs"));
	qputenv("QT_QPA_EGLFS_INTEGRATION", QByteArray("none"));
	qputenv("QT_QPA_EGLFS_DISABLE_INPUT", QByteArray("1"));
	//qputenv("QT_QUICK_BACKEND", QByteArray("opengl"));

	QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts, true);

	static int argc = 1;
	static char arg0[] = "enigma2-qml";
	static char *argv[] = { arg0, nullptr };
	s_qtApplication = new QGuiApplication(argc, argv);
	if (!s_qtApplication)
	{
		error = QStringLiteral("Could not create QGuiApplication.");
		return false;
	}
	return true;
}

QString componentErrors(const QQmlComponent &component)
{
	QStringList messages;
	const QList<QQmlError> errors = component.errors();
	for (const QQmlError &entry : errors)
		messages << entry.toString();
	return messages.join(QLatin1Char('\n'));
}
}

class eQmlRenderer::Impl
{
public:
	Impl()
		: engine(nullptr), control(nullptr), window(nullptr), root(nullptr),
		  context(nullptr), surface(nullptr), fbo(nullptr), width(0), height(0),
		  running(false)
	{
	}

	~Impl()
	{
		stop();
	}

	bool start(const std::string &qmlFile, int requestedWidth, int requestedHeight)
	{
		stop();
		lastError.clear();

		if (!ensureQtApplication(lastError))
			return false;

		ePtr<gMainDC> mainDc;
		if (gMainDC::getInstance(mainDc) != 0)
		{
			lastError = QStringLiteral("Enigma2 main display (gMainDC) is not available.");
			return false;
		}

		const eSize displaySize = mainDc->size();
		width = requestedWidth > 0 ? requestedWidth : displaySize.width();
		height = requestedHeight > 0 ? requestedHeight : displaySize.height();
		if (width <= 0 || height <= 0)
		{
			lastError = QStringLiteral("Invalid QML output size.");
			return false;
		}

		QSurfaceFormat format;
		format.setRenderableType(QSurfaceFormat::OpenGLES);
		format.setVersion(2, 0);
		format.setRedBufferSize(8);
		format.setGreenBufferSize(8);
		format.setBlueBufferSize(8);
		format.setAlphaBufferSize(8);
		format.setDepthBufferSize(0);
		format.setStencilBufferSize(8);
		format.setSwapBehavior(QSurfaceFormat::SingleBuffer);

		context = new QOpenGLContext();
		context->setFormat(format);
		if (!context->create())
		{
			lastError = QStringLiteral("QOpenGLContext::create() failed.");
			stop();
			return false;
		}

		surface = new QOffscreenSurface();
		surface->setFormat(context->format());
		surface->create();
		if (!surface->isValid() || !context->makeCurrent(surface))
		{
			lastError = QStringLiteral("Could not create or activate the EGL offscreen surface.");
			stop();
			return false;
		}

		control = new QQuickRenderControl();
		window = new QQuickWindow(control);
		window->setGeometry(0, 0, width, height);
		window->setColor(QColor(0, 0, 0, 255));
		window->setPersistentSceneGraph(true);
		window->setPersistentOpenGLContext(true);

		QObject::connect(control, &QQuickRenderControl::renderRequested,
			[this]() { dirty = true; });
		QObject::connect(control, &QQuickRenderControl::sceneChanged,
			[this]() { dirty = true; });

		/* QQuickRenderControl must initialize its scene graph with the GL context current. */
		control->initialize(context);

		QOpenGLFramebufferObjectFormat fboFormat;
		fboFormat.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
		fboFormat.setInternalTextureFormat(GL_RGBA);
		fbo = new QOpenGLFramebufferObject(QSize(width, height), fboFormat);
		if (!fbo->isValid())
		{
			lastError = QStringLiteral("Could not allocate the Qt Quick framebuffer object.");
			stop();
			return false;
		}
		window->setRenderTarget(fbo);

		engine = new QQmlEngine();
		engine->addImportPath(QStringLiteral("/usr/lib/qt5/qml"));
		engine->addImportPath(QStringLiteral("/usr/lib/qml"));

		const QString localFile = QString::fromUtf8(qmlFile.c_str());
		if (!QFileInfo::exists(localFile))
		{
			lastError = QStringLiteral("QML file does not exist: ") + localFile;
			stop();
			return false;
		}

		QQmlComponent component(engine, QUrl::fromLocalFile(localFile));
		QObject *object = component.create();
		if (!object)
		{
			lastError = componentErrors(component);
			if (lastError.isEmpty())
				lastError = QStringLiteral("QQmlComponent::create() returned null.");
			stop();
			return false;
		}

		root = qobject_cast<QQuickItem *>(object);
		if (!root)
		{
			delete object;
			lastError = QStringLiteral("The QML root object must inherit QQuickItem (for example Item or Rectangle).");
			stop();
			return false;
		}

		root->setParent(window);
		root->setParentItem(window->contentItem());
		root->setWidth(width);
		root->setHeight(height);
		root->forceActiveFocus();

		control->polishItems();
		control->sync();
		control->render();
		context->doneCurrent();

		dirty = true;
		running = true;
		return true;
	}

	bool present(const QImage &source)
	{
		ePtr<gMainDC> mainDc;
		if (gMainDC::getInstance(mainDc) != 0)
			return fail(QStringLiteral("gMainDC disappeared while QML was running."));

		const eSize displaySize = mainDc->size();
		QImage frame = source;
		if (frame.size() != QSize(displaySize.width(), displaySize.height()))
			frame = frame.scaled(displaySize.width(), displaySize.height(), Qt::IgnoreAspectRatio, Qt::FastTransformation);
		frame = frame.convertToFormat(QImage::Format_ARGB32_Premultiplied);

		ePtr<gPixmap> pixmap = new gPixmap(eSize(displaySize.width(), displaySize.height()), 32, gPixmap::accelNever);
		if (!pixmap || !pixmap->surface || !pixmap->surface->data || pixmap->surface->bpp != 32)
			return fail(QStringLiteral("Could not allocate a 32-bit Enigma2 output pixmap."));

		gUnmanagedSurface *target = pixmap->surface;
		const int requiredStride = displaySize.width() * 4;
		if (target->stride < requiredStride)
			return fail(QStringLiteral("Enigma2 output stride is smaller than the 32-bit frame width."));
		const int rowBytes = requiredStride;
		for (int y = 0; y < displaySize.height(); ++y)
		{
			unsigned char *dst = static_cast<unsigned char *>(target->data) + y * target->stride;
			const unsigned char *src = frame.constScanLine(y);
			std::memcpy(dst, src, rowBytes);
		}

		/*
		 * gPainter queues the blit on Enigma2's existing GDI render queue.
		 * The command retains its pixmap reference until the render thread consumes it.
		 */
		gPainter painter(mainDc);
		const eRect fullScreen(ePoint(0, 0), eSize(displaySize.width(), displaySize.height()));
		painter.blit(pixmap.operator->(), fullScreen, fullScreen, 0);
		/* gFBDC presents its framebuffer on flush; blit alone only updates GDI memory. */
		painter.flush();
		return true;
	}

	bool processFrame()
	{
		if (!running || !s_qtApplication || !context || !surface || !control || !fbo)
			return false;

		/* Pump Qt timers/animations from Enigma2's own event loop. */
		QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
		if (!dirty)
			return true;
		if (!context->makeCurrent(surface))
			return fail(QStringLiteral("Could not make the Qt Quick EGL context current."));

		control->polishItems();
		control->sync();
		control->render();
		QImage frame = fbo->toImage();
		context->doneCurrent();

		if (frame.isNull())
			return fail(QStringLiteral("QOpenGLFramebufferObject::toImage() returned an empty frame."));
		dirty = false;
		return present(frame);
	}

	void sendKey(int key, int modifiers, bool pressed)
	{
		if (!running || !window)
			return;
		QKeyEvent event(pressed ? QEvent::KeyPress : QEvent::KeyRelease,
			key, static_cast<Qt::KeyboardModifiers>(modifiers));
		QCoreApplication::sendEvent(window, &event);
		dirty = true;
	}

	void stop()
	{
		running = false;
		if (context && surface && context->makeCurrent(surface))
		{
			if (window)
				window->setRenderTarget(static_cast<QOpenGLFramebufferObject *>(nullptr));
			if (control)
				control->invalidate();
			context->doneCurrent();
		}
		delete window;
		window = nullptr;
		root = nullptr;
		delete engine;
		engine = nullptr;
		delete fbo;
		fbo = nullptr;
		delete control;
		control = nullptr;
		delete surface;
		surface = nullptr;
		delete context;
		context = nullptr;
		width = 0;
		height = 0;
		dirty = false;
	}

	bool fail(const QString &message)
	{
		lastError = message;
		qWarning() << "[E2QML]" << message;
		return false;
	}

	QQmlEngine *engine;
	QQuickRenderControl *control;
	QQuickWindow *window;
	QQuickItem *root;
	QOpenGLContext *context;
	QOffscreenSurface *surface;
	QOpenGLFramebufferObject *fbo;
	int width;
	int height;
	bool running;
	bool dirty = false;
	QString lastError;
};

eQmlRenderer::eQmlRenderer()
	: m_impl(new Impl())
{
}

eQmlRenderer::~eQmlRenderer()
{
	delete m_impl;
}

bool eQmlRenderer::start(const std::string &qmlFile, int width, int height)
{
	return m_impl->start(qmlFile, width, height);
}

bool eQmlRenderer::processFrame()
{
	return m_impl->processFrame();
}

void eQmlRenderer::sendKeyPress(int key, int modifiers)
{
	m_impl->sendKey(key, modifiers, true);
}

void eQmlRenderer::sendKeyRelease(int key, int modifiers)
{
	m_impl->sendKey(key, modifiers, false);
}

void eQmlRenderer::stop()
{
	m_impl->stop();
}

bool eQmlRenderer::isRunning() const
{
	return m_impl->running;
}

std::string eQmlRenderer::lastError() const
{
	const QByteArray encoded = m_impl->lastError.toUtf8();
	return std::string(encoded.constData(), static_cast<size_t>(encoded.size()));
}
