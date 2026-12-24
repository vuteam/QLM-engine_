#include <lib/gdi/eqmlrenderer.h>

#include <lib/gdi/gmaindc.h>
#include <lib/gdi/gpixmap.h>
#include <lib/gdi/grc.h>
#include <lib/gdi/erect.h>

#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFramebufferObjectFormat>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QPainter>
#include <QPen>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QSurfaceFormat>
#include <QStringList>
#include <QVariant>
#include <QUrl>
#include <QDebug>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
QGuiApplication *s_qtApplication = nullptr;

/*
 * GPU overlay helper for lightweight focus borders. A rounded-rectangle
 * outline is rendered by GLES into a small FBO and read back as a small
 * RGBA buffer. Kept for the process lifetime (shared GL context).
 */
QOpenGLShaderProgram *s_borderProgram = nullptr;
GLuint s_borderFbo = 0;
GLuint s_borderTexture = 0;

bool ensureBorderProgram()
{
    if (s_borderProgram && s_borderProgram->isLinked())
        return true;
    delete s_borderProgram;
    s_borderProgram = new QOpenGLShaderProgram();
    static const char *vertexSource =
        "attribute vec2 aPos;\n"
        "uniform vec2 uSize;\n"
        "varying vec2 vPos;\n"
        "void main() {\n"
        "    vPos = (aPos * 0.5 + 0.5) * uSize;\n"
        "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
        "}\n";
    static const char *fragmentSource =
        "precision mediump float;\n"
        "varying vec2 vPos;\n"
        "uniform vec2 uSize;\n"
        "uniform float uRadius;\n"
        "uniform float uThickness;\n"
        "float roundedBox(vec2 p, vec2 b, float r) {\n"
        "    vec2 q = abs(p) - b + vec2(r);\n"
        "    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;\n"
        "}\n"
        "void main() {\n"
        "    vec2 p = vPos - uSize * 0.5;\n"
        "    float d = roundedBox(p, uSize * 0.5, uRadius);\n"
        "    float outer = 1.0 - smoothstep(-0.75, 0.75, d);\n"
        "    float inner = 1.0 - smoothstep(-0.75, 0.75, d + uThickness);\n"
        "    float alpha = clamp(outer - inner, 0.0, 1.0);\n"
        "    gl_FragColor = vec4(1.0, 1.0, 1.0, alpha);\n"
        "}\n";
    s_borderProgram->bindAttributeLocation("aPos", 0);
    if (!s_borderProgram->addShaderFromSourceCode(
            QOpenGLShader::Vertex, vertexSource) ||
        !s_borderProgram->addShaderFromSourceCode(
            QOpenGLShader::Fragment, fragmentSource) ||
        !s_borderProgram->link())
    {
        qWarning() << "[E2QML] Border shader failed:"
                   << s_borderProgram->log();
        delete s_borderProgram;
        s_borderProgram = nullptr;
        return false;
    }
    return true;
}

bool renderBorderRgba(QOpenGLContext *ctx, int w, int h, int radius,
                      int thickness, std::vector<unsigned char> &pixels)
{
    if (!ctx || !ctx->isValid() || !ensureBorderProgram())
        return false;

    QOpenGLFunctions *f = ctx->functions();
    GLint prevFbo = 0;
    GLint prevViewport[4] = { 0, 0, 0, 0 };
    f->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    f->glGetIntegerv(GL_VIEWPORT, prevViewport);

    if (!s_borderFbo || !s_borderTexture)
    {
        f->glGenTextures(1, &s_borderTexture);
        f->glBindTexture(GL_TEXTURE_2D, s_borderTexture);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        f->glGenFramebuffers(1, &s_borderFbo);
        f->glBindFramebuffer(GL_FRAMEBUFFER, s_borderFbo);
        f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                  GL_TEXTURE_2D, s_borderTexture, 0);
    }
    else
    {
        f->glBindTexture(GL_TEXTURE_2D, s_borderTexture);
        f->glBindFramebuffer(GL_FRAMEBUFFER, s_borderFbo);
    }

    f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0,
                    GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    bool ok = f->glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
              GL_FRAMEBUFFER_COMPLETE;
    if (ok)
    {
        f->glViewport(0, 0, w, h);
        f->glDisable(GL_BLEND);
        f->glDisable(GL_DEPTH_TEST);
        f->glDisable(GL_STENCIL_TEST);
        f->glDisable(GL_SCISSOR_TEST);
        f->glDisable(GL_CULL_FACE);
        f->glDisable(GL_DITHER);
        f->glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        f->glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        f->glClear(GL_COLOR_BUFFER_BIT);

        static const GLfloat vertices[] = {
            -1.0f, -1.0f,  1.0f, -1.0f,  -1.0f, 1.0f,  1.0f, 1.0f
        };
        QOpenGLShaderProgram *program = s_borderProgram;
        if (program->bind())
        {
            program->setUniformValue("uSize", (GLfloat)w, (GLfloat)h);
            program->setUniformValue("uRadius", (GLfloat)radius);
            program->setUniformValue("uThickness", (GLfloat)thickness);
            int loc = program->attributeLocation("aPos");
            program->enableAttributeArray(loc);
            program->setAttributeArray(loc, vertices, 2);
            f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            program->disableAttributeArray(loc);
            program->release();

            pixels.resize(static_cast<size_t>(w) * h * 4);
            f->glPixelStorei(GL_PACK_ALIGNMENT, 4);
            f->glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                            pixels.data());
        }
        else
            ok = false;
    }

    f->glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    f->glViewport(prevViewport[0], prevViewport[1],
                  prevViewport[2], prevViewport[3]);
    return ok;
}

bool renderBorderCpu(int w, int h, int radius, int thickness,
                     std::vector<unsigned char> &pixels)
{
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    QPen pen(QColor(255, 255, 255));
    pen.setWidth(thickness);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    const qreal half = thickness / 2.0;
    painter.drawRoundedRect(
        QRectF(half, half, w - thickness, h - thickness), radius, radius);
    painter.end();
    const int rowBytes = w * 4;
    pixels.resize(static_cast<size_t>(h) * rowBytes);
    for (int y = 0; y < h; ++y)
        memcpy(pixels.data() + static_cast<size_t>(y) * rowBytes,
               image.constScanLine(y), rowBytes);
    return true;
}

/*
 * Warm-start cache, intentionally kept alive for the process lifetime:
 * recreating the GL context, QQmlEngine and compiled QML component on
 * every screen open costs hundreds of milliseconds on embedded GPUs.
 * Keyed by path + size + modification time so edited QML files are
 * never served stale.
 */
QOpenGLContext *s_sharedContext = nullptr;
QOffscreenSurface *s_sharedSurface = nullptr;
QQmlEngine *s_sharedEngine = nullptr;
std::map<std::string, QQmlComponent *> s_components;

bool ensureQtApplication(QString &error)
{
    /*
     * Do not force QT_QUICK_BACKEND=opengl here. In Qt 5.15 the OpenGL
     * scene graph is the normal backend when Qt Quick was built with OpenGL.
     * Forcing a backend name can make Qt search for a platform plugin that
     * is not installed on embedded OpenPLi images.
     */
    qunsetenv("QT_QUICK_BACKEND");

    QCoreApplication *existing = QCoreApplication::instance();
    if (existing)
    {
        QGuiApplication *gui = qobject_cast<QGuiApplication *>(existing);
        if (!gui)
        {
            error = QStringLiteral(
                "A non-GUI QCoreApplication already exists in Enigma2.");
            return false;
        }

        s_qtApplication = gui;
        return true;
    }

    /*
     * E2QML currently uses an EGL offscreen surface and renders into an FBO.
     * The QML window is controlled by QQuickRenderControl and is never shown
     * as a second visible fullscreen window.
     */
    if (qgetenv("QT_QPA_PLATFORM").isEmpty())
        qputenv("QT_QPA_PLATFORM", QByteArray("eglfs"));

    /*
     * Embedded images ship no fonts in /usr/lib/fonts, which is where
     * Qt's platform font database looks by default - with no fonts at
     * all, QML Text renders nothing. Enigma2's own fonts are already
     * installed in /usr/share/enigma2/fonts, so point Qt there.
     */
    if (qgetenv("QT_QPA_FONTDIR").isEmpty())
        qputenv("QT_QPA_FONTDIR", QByteArray("/usr/share/enigma2/fonts"));

    qputenv("QT_QPA_EGLFS_INTEGRATION", QByteArray("none"));
    qputenv("QT_QPA_EGLFS_DISABLE_INPUT", QByteArray("1"));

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

    qInfo() << "[E2QML] QGuiApplication created; platform:"
            << QGuiApplication::platformName();

    /* Register Enigma2's fonts explicitly as application fonts, too. */
    static const char *fontFiles[] = {
        "/usr/share/enigma2/fonts/DejaVuSans.ttf",
        "/usr/share/enigma2/fonts/LiberationSans-Regular.ttf",
        "/usr/share/enigma2/fonts/LiberationSans-Bold.ttf",
        "/usr/share/enigma2/fonts/LiberationSans-Italic.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/lib/fonts/DejaVuSans.ttf",
    };
    QStringList families;
    for (const char *file : fontFiles)
    {
        if (!QFileInfo::exists(file))
            continue;
        const int id = QFontDatabase::addApplicationFont(file);
        if (id >= 0)
            families << QFontDatabase::applicationFontFamilies(id);
    }
    if (!families.isEmpty())
    {
        const QString preferred = families.contains("DejaVu Sans")
            ? QStringLiteral("DejaVu Sans") : families.first();
        QGuiApplication::setFont(QFont(preferred));
        qInfo() << "[E2QML] Fonts loaded:" << families
                << "default font:" << preferred;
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
          running(false), dirty(false)
    {
    }

    ~Impl()
    {
        stop();
    }

    bool createFramebuffer()
    {
        if (fbo)
            return true;

        if (!context || !context->isValid() ||
            QOpenGLContext::currentContext() != context)
        {
            lastError = QStringLiteral(
                "E2QML: Cannot create FBO without the E2QML GL context current.");
            qWarning() << lastError;
            return false;
        }

        QOpenGLFramebufferObjectFormat fboFormat;
        fboFormat.setAttachment(
            QOpenGLFramebufferObject::CombinedDepthStencil);
        fboFormat.setInternalTextureFormat(GL_RGBA);
        fboFormat.setSamples(0);

        fbo = new QOpenGLFramebufferObject(
            QSize(width, height), fboFormat);

        if (!fbo || !fbo->isValid())
        {
            delete fbo;
            fbo = nullptr;
            lastError = QStringLiteral(
                "E2QML: Could not allocate a valid Qt Quick framebuffer object.");
            qWarning() << lastError;
            return false;
        }

        window->setRenderTarget(fbo);

        qInfo() << "[E2QML] FBO created:" << fbo->size()
                << "texture:" << fbo->texture();
        return true;
    }

    bool start(const std::string &qmlFile,
               int requestedWidth,
               int requestedHeight,
               bool renderFirstFrame)
    {
        stop();
        lastError.clear();

        if (!ensureQtApplication(lastError))
            return false;

        ePtr<gMainDC> mainDc;
        if (gMainDC::getInstance(mainDc) != 0)
        {
            lastError = QStringLiteral(
                "Enigma2 main display (gMainDC) is not available.");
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

        qInfo() << "[E2QML] Starting renderer:" << width << "x" << height;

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

        if (s_sharedContext && s_sharedContext->isValid())
        {
            context = s_sharedContext;
        }
        else
        {
            context = new QOpenGLContext();
            context->setFormat(format);

            if (!context->create())
            {
                lastError = QStringLiteral(
                    "E2QML: QOpenGLContext::create() failed.");
                qWarning() << lastError;
                delete context;
                context = nullptr;
                stop();
                return false;
            }
            s_sharedContext = context;
        }

        qInfo() << "[E2QML] OpenGL context created:" << context->format();

        if (s_sharedSurface && s_sharedSurface->isValid())
        {
            surface = s_sharedSurface;
        }
        else
        {
            surface = new QOffscreenSurface();
            surface->setFormat(context->format());
            surface->create();

            if (!surface->isValid())
            {
                lastError = QStringLiteral(
                    "E2QML: EGL offscreen surface is invalid.");
                qWarning() << lastError;
                delete surface;
                surface = nullptr;
                stop();
                return false;
            }
            s_sharedSurface = surface;
        }

        if (!context->makeCurrent(surface))
        {
            lastError = QStringLiteral(
                "E2QML: Could not make the EGL offscreen surface current.");
            qWarning() << lastError;
            stop();
            return false;
        }

        control = new QQuickRenderControl();
        window = new QQuickWindow(control);
        window->setGeometry(0, 0, width, height);
        /* Transparent clear: areas no QML item paints keep alpha=0 in
         * the framebuffer, so the hardware video plane below the OSD
         * (the running channel) shows through there. */
        window->setColor(QColor(0, 0, 0, 0));
        window->setPersistentSceneGraph(true);
        window->setPersistentOpenGLContext(true);

        QObject::connect(control,
            &QQuickRenderControl::renderRequested,
            window,
            [this]() { dirty = true; });

        QObject::connect(control,
            &QQuickRenderControl::sceneChanged,
            window,
            [this]() { dirty = true; });

        /*
         * Qt 5.15 expects the FBO to be created after the scene graph has
         * initialized. Keep this signal connection before initialize().
         */
        QObject::connect(window,
            &QQuickWindow::sceneGraphInitialized,
            window,
            [this]()
            {
                qInfo() << "[E2QML] Scene graph initialized";
                if (!createFramebuffer())
                    dirty = false;
            });

        QObject::connect(window,
            &QQuickWindow::sceneGraphInvalidated,
            window,
            [this]()
            {
                qInfo() << "[E2QML] Scene graph invalidated";
                delete fbo;
                fbo = nullptr;
            });

        QObject::connect(window,
            &QQuickWindow::sceneGraphError,
            window,
            [this](QQuickWindow::SceneGraphError error,
                   const QString &message)
            {
                lastError = message;
                qWarning() << "[E2QML] Scene graph error:" << error << message;
            });

        /* initialize() must be called with the GL context current. */
        control->initialize(context);

        /*
         * Some Qt 5 platform builds emit sceneGraphInitialized during
         * initialize(), others may defer it until synchronization. If the
         * signal has not created the FBO yet, synchronize once and retry.
         */
        if (!fbo)
        {
            control->polishItems();
            control->sync();
        }
        if (!fbo && !createFramebuffer())
        {
            if (lastError.isEmpty())
                lastError = QStringLiteral(
                    "E2QML: Scene graph initialized without an FBO.");
            qWarning() << lastError;
            context->doneCurrent();
            stop();
            return false;
        }

        if (s_sharedEngine)
        {
            engine = s_sharedEngine;
        }
        else
        {
            engine = new QQmlEngine();
            engine->addImportPath(QStringLiteral("/usr/lib/qt5/qml"));
            engine->addImportPath(QStringLiteral("/usr/lib/qml"));
            s_sharedEngine = engine;
        }

        const QString localFile = QString::fromUtf8(qmlFile.c_str());
        if (!QFileInfo::exists(localFile))
        {
            lastError = QStringLiteral("QML file does not exist: ") + localFile;
            qWarning() << "[E2QML]" << lastError;
            context->doneCurrent();
            stop();
            return false;
        }

        qInfo() << "[E2QML] Loading QML:" << localFile;
        const QFileInfo qmlInfo(localFile);
        const std::string componentKey = qmlFile + "#"
            + std::to_string(qmlInfo.size()) + "#"
            + qmlInfo.lastModified().toString(Qt::ISODateWithMs).toUtf8().constData();
        QQmlComponent *componentPtr = nullptr;
        const auto cachedComponent = s_components.find(componentKey);
        if (cachedComponent != s_components.end())
            componentPtr = cachedComponent->second;
        else
        {
            componentPtr = new QQmlComponent(
                engine, QUrl::fromLocalFile(localFile));
            s_components[componentKey] = componentPtr;
        }
        QObject *object = componentPtr->create();

        if (!object)
        {
            lastError = componentErrors(*componentPtr);
            if (lastError.isEmpty())
                lastError = QStringLiteral(
                    "QQmlComponent::create() returned null.");
            qWarning() << "[E2QML] QML creation failed:" << lastError;
            context->doneCurrent();
            stop();
            return false;
        }

        root = qobject_cast<QQuickItem *>(object);
        if (!root)
        {
            delete object;
            lastError = QStringLiteral(
                "The QML root object must inherit QQuickItem (Item or Rectangle).");
            qWarning() << "[E2QML]" << lastError;
            context->doneCurrent();
            stop();
            return false;
        }

        root->setParent(window);
        root->setParentItem(window->contentItem());
        root->setWidth(width);
        root->setHeight(height);
        root->forceActiveFocus();

        if (!renderFirstFrame)
        {
            /* Caller renders the populated first frame itself, e.g. via
             * processFrame(false) after setting QML properties. */
            running = true;
            return true;
        }

        /*
         * Produce and present the first frame synchronously. This avoids an
         * empty/black Enigma2 screen while waiting for the Python timer's
         * first processFrame() call.
         */
        /*
         * Two passes: text layout/polish may only settle after the first
         * sync, so render once more before reading back the FBO.
         */
        for (int pass = 0; pass < 2; ++pass)
        {
            dirty = false;
            control->polishItems();
            control->sync();
            control->render();
        }
        context->functions()->glFinish();

        QImage firstFrame = fbo->toImage();
        context->doneCurrent();

        if (firstFrame.isNull())
        {
            lastError = QStringLiteral(
                "E2QML: Initial framebuffer readback returned an empty image.");
            qWarning() << lastError;
            stop();
            return false;
        }

        qInfo() << "[E2QML] First frame rendered:" << firstFrame.size()
                << "centre pixel: 0x"
                << QString::number(
                       firstFrame.pixel(firstFrame.rect().center()), 16);

        running = true;
        /*
         * Cache only, do not blit yet: this screen has not been shown, so
         * its first paint would erase a blit submitted now. The first
         * processFrame() tick (after that paint) presents the cached frame.
         */
        if (!present(firstFrame, false))
        {
            running = false;
            stop();
            return false;
        }

        qInfo() << "[E2QML] First frame cached; presented on first tick";
        return true;
    }

    bool present(const QImage &source, bool submit = true)
    {
        ePtr<gMainDC> mainDc;
    
        if (gMainDC::getInstance(mainDc) != 0)
            return fail(QStringLiteral(
                "gMainDC disappeared while QML was running."));
    
        const eSize displaySize = mainDc->size();
    
        QImage frame = source;
    
        if (frame.size() != QSize(
                displaySize.width(),
                displaySize.height()))
        {
            frame = frame.scaled(
                displaySize.width(),
                displaySize.height(),
                Qt::IgnoreAspectRatio,
                Qt::FastTransformation);
        }
    
        frame = frame.convertToFormat(
            QImage::Format_ARGB32_Premultiplied);

        /* Kept so processFrame() can re-present it after Enigma2 repaints. */
        const bool sameFrame = cachedPixmap
            && cachedFrame.cacheKey() == frame.cacheKey();
        cachedFrame = frame;

        if (sameFrame && !submit)
            return true;

        ePtr<gPixmap> pixmap = sameFrame ? cachedPixmap : ePtr<gPixmap>(new gPixmap(
            eSize(displaySize.width(), displaySize.height()),
            32,
            gPixmap::accelNever));
    
        if (!pixmap || !pixmap->surface ||
            !pixmap->surface->data ||
            pixmap->surface->bpp != 32)
        {
            return fail(QStringLiteral(
                "Could not allocate output pixmap."));
        }
    
        gUnmanagedSurface *target = pixmap->surface;
    
        const int rowBytes = displaySize.width() * 4;
    
        if (target->stride < rowBytes)
            return fail(QStringLiteral(
                "Invalid GDI output stride."));
    
        /* Zero iterations when re-presenting the identical frame. */
        for (int y = sameFrame ? displaySize.height() : 0;
             y < displaySize.height(); ++y)
        {
            unsigned char *dst =
                static_cast<unsigned char *>(target->data)
                + y * target->stride;
    
            const unsigned char *src =
                frame.constScanLine(y);
    
            std::memcpy(dst, src, rowBytes);
        }

        /* Latest frame as pixmap, also when not submitting it: Python
         * can present it through an ePixmap widget in the paint pass. */
        cachedPixmap = pixmap;
        if (!sameFrame)
            ++frameSerialValue;

        if (!submit)
            return true;

        /*
         * Submit QML frame to Enigma2 GDI.
         */
    
        gPainter painter(mainDc);
    
        const eRect fullScreen(
            ePoint(0, 0),
            eSize(displaySize.width(), displaySize.height()));
    
        // Important: reset any previous drawing offset.
        painter.resetOffset();
    
        // IMPORTANT FIX:
        // Set a valid full-screen clipping region.
        painter.resetClip(gRegion(fullScreen));
    
        // Draw QML framebuffer.
        painter.blit(
            pixmap.operator->(),
            fullScreen,
            fullScreen,
            0);
    
        // Present framebuffer.
        painter.flush();

        return true;
    }

    bool processFrame(bool submit)
    {
        if (!running || !s_qtApplication || !context || !surface ||
            !control || !window || !fbo)
        {
            return false;
        }

        /* Process Qt timers, animations and queued QML events. */
        QCoreApplication::processEvents(QEventLoop::AllEvents, 2);

        if (!dirty)
        {
            /*
             * Static scene: nothing new to render, but an Enigma2 repaint
             * of this screen is queued after our blit in the gRC opcode
             * queue and erases it (eWidgetDesktop::paintBackground()
             * clears the background region when the screen is shown).
             * Re-present the cached frame so the QML blit stays the last
             * writer on gMainDC.
             */
            if (cachedFrame.isNull())
                return true;
            return present(cachedFrame, submit);
        }

        if (!context->makeCurrent(surface))
            return fail(QStringLiteral(
                "Could not make the Qt Quick EGL context current."));

        /*
         * Clear before rendering, not after it. If QML requests another frame
         * during polish/sync/render, the signal can set dirty back to true.
         */
        dirty = false;

        control->polishItems();
        const bool synchronized = control->sync();
        Q_UNUSED(synchronized);
        control->render();

        /* No glFinish() here: toImage() readback synchronizes implicitly,
         * and an extra finish stalls every animated frame. */
        QImage frame = fbo->toImage();
        context->doneCurrent();

        if (frame.isNull())
            return fail(QStringLiteral(
                "QOpenGLFramebufferObject::toImage() returned an empty frame."));

        const bool presented = present(frame, submit);
        if (presented && !submit)
            dirty = false; /* cached frame is current; next tick only blits */
        return presented;
    }

    void sendKey(int key, int modifiers, bool pressed)
    {
        if (!running || !window)
            return;

        QKeyEvent event(
            pressed ? QEvent::KeyPress : QEvent::KeyRelease,
            key,
            static_cast<Qt::KeyboardModifiers>(modifiers));

        QCoreApplication::sendEvent(window, &event);
        dirty = true;
    }

    bool setStringProperty(const std::string &name,
                           const std::string &value)
    {
        if (!root)
            return fail(QStringLiteral(
                "E2QML: No QML root to set property on."));
        if (!root->setProperty(name.c_str(),
                QVariant(QString::fromUtf8(value.c_str(),
                    static_cast<int>(value.size())))))
            return fail(QStringLiteral("E2QML: No such QML property: ")
                + QString::fromUtf8(name.c_str()));
        dirty = true;
        return true;
    }

    bool setIntProperty(const std::string &name, int value)
    {
        if (!root)
            return fail(QStringLiteral(
                "E2QML: No QML root to set property on."));
        if (!root->setProperty(name.c_str(), QVariant(value)))
            return fail(QStringLiteral("E2QML: No such QML property: ")
                + QString::fromUtf8(name.c_str()));
        dirty = true;
        return true;
    }

    int getIntProperty(const std::string &name, int defaultValue) const
    {
        if (!root)
            return defaultValue;
        const QVariant value = root->property(name.c_str());
        return value.isValid() ? value.toInt() : defaultValue;
    }

    std::string getStringProperty(const std::string &name,
                                  const std::string &defaultValue) const
    {
        if (!root)
            return defaultValue;
        const QVariant value = root->property(name.c_str());
        if (!value.isValid())
            return defaultValue;
        const QByteArray encoded = value.toString().toUtf8();
        return std::string(encoded.constData(),
                           static_cast<size_t>(encoded.size()));
    }

    void getPixmap(ePtr<gPixmap> &out)
    {
        out = cachedPixmap;
    }

    void createBorderPixmap(ePtr<gPixmap> &out,
                            int w, int h, int radius, int thickness)
    {
        out = nullptr;
        if (w <= 0 || h <= 0)
            return;
        const int maxInset = (w < h ? w : h) / 2;
        if (thickness < 1)
            thickness = 1;
        if (thickness > maxInset && maxInset > 0)
            thickness = maxInset;
        if (radius < 0)
            radius = 0;
        if (radius > maxInset)
            radius = maxInset;

        std::vector<unsigned char> pixels;
        bool ok = false;
        if (context && surface && context->isValid() &&
            context->makeCurrent(surface))
        {
            ok = renderBorderRgba(context, w, h, radius, thickness, pixels);
            context->doneCurrent();
        }
        if (!ok)
            ok = renderBorderCpu(w, h, radius, thickness, pixels);
        if (!ok)
            return;

        const int rowBytes = w * 4;
        if (pixels.size() < static_cast<size_t>(rowBytes) * h)
            return;

        ePtr<gPixmap> pixmap = new gPixmap(
            eSize(w, h), 32, gPixmap::accelNever);
        if (!pixmap || !pixmap->surface ||
            !pixmap->surface->data || pixmap->surface->bpp != 32)
            return;
        gUnmanagedSurface *target = pixmap->surface;
        if (target->stride < rowBytes)
            return;
        /* The shader writes straight white with coverage alpha; white is
         * byte-order independent, so the buffer maps directly to the
         * 32bpp surface layout. */
        for (int y = 0; y < h; ++y)
            memcpy(static_cast<unsigned char *>(target->data)
                       + y * target->stride,
                   pixels.data() + static_cast<size_t>(y) * rowBytes,
                   rowBytes);
        out = pixmap;
    }

    void stop()
    {
        running = false;

        if (context && surface && context->isValid() &&
            context->makeCurrent(surface))
        {
            if (window)
                window->setRenderTarget(
                    static_cast<QOpenGLFramebufferObject *>(nullptr));

            if (control)
                control->invalidate();

            context->functions()->glFinish();
            context->doneCurrent();
        }
        else if (control)
        {
            qWarning() << "[E2QML] Stop: GL context was not current;"
                       << "releasing Qt Quick objects best-effort.";
        }

        /* sceneGraphInvalidated may already have deleted the FBO. */
        delete fbo;
        fbo = nullptr;

        delete window;
        window = nullptr;
        root = nullptr;

        delete control;
        control = nullptr;

        /*
         * Engine, GL context, offscreen surface and compiled QML
         * components are shared (see warm-start cache above) and are
         * intentionally kept alive for the next start(). Only detach
         * them from this instance here.
         */
        engine = nullptr;
        surface = nullptr;
        context = nullptr;

        width = 0;
        height = 0;
        dirty = false;
        cachedFrame = QImage();
        cachedPixmap = nullptr;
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
    bool dirty;
    QString lastError;
    QImage cachedFrame;
    ePtr<gPixmap> cachedPixmap;
    int frameSerialValue = 0;
};

eQmlRenderer::eQmlRenderer()
    : m_impl(new Impl())
{
}

eQmlRenderer::~eQmlRenderer()
{
    delete m_impl;
    m_impl = nullptr;
}

bool eQmlRenderer::start(
    const std::string &qmlFile, int width, int height, bool renderFirstFrame)
{
    return m_impl && m_impl->start(qmlFile, width, height, renderFirstFrame);
}

bool eQmlRenderer::processFrame(bool submit)
{
    return m_impl && m_impl->processFrame(submit);
}

void eQmlRenderer::sendKeyPress(int key, int modifiers)
{
    if (m_impl)
        m_impl->sendKey(key, modifiers, true);
}

void eQmlRenderer::sendKeyRelease(int key, int modifiers)
{
    if (m_impl)
        m_impl->sendKey(key, modifiers, false);
}

bool eQmlRenderer::setStringProperty(const std::string &name,
                                     const std::string &value)
{
    return m_impl && m_impl->setStringProperty(name, value);
}

bool eQmlRenderer::setIntProperty(const std::string &name, int value)
{
    return m_impl && m_impl->setIntProperty(name, value);
}

int eQmlRenderer::getIntProperty(const std::string &name,
                                 int defaultValue) const
{
    return m_impl ? m_impl->getIntProperty(name, defaultValue)
                  : defaultValue;
}

std::string eQmlRenderer::getStringProperty(
    const std::string &name, const std::string &defaultValue) const
{
    return m_impl ? m_impl->getStringProperty(name, defaultValue)
                  : defaultValue;
}

void eQmlRenderer::getPixmap(ePtr<gPixmap> &pixmap)
{
    if (m_impl)
        m_impl->getPixmap(pixmap);
    else
        pixmap = nullptr;
}

void eQmlRenderer::createBorderPixmap(ePtr<gPixmap> &pixmap, int w, int h,
                                      int radius, int thickness)
{
    if (m_impl)
        m_impl->createBorderPixmap(pixmap, w, h, radius, thickness);
    else
        pixmap = nullptr;
}

int eQmlRenderer::frameSerial() const
{
    return m_impl ? m_impl->frameSerialValue : 0;
}

void eQmlRenderer::stop()
{
    if (m_impl)
        m_impl->stop();
}

bool eQmlRenderer::isRunning() const
{
    return m_impl && m_impl->running;
}

std::string eQmlRenderer::lastError() const
{
    if (!m_impl)
        return std::string("E2QML renderer implementation is unavailable.");

    const QByteArray encoded = m_impl->lastError.toUtf8();
    return std::string(
        encoded.constData(), static_cast<size_t>(encoded.size()));
}
