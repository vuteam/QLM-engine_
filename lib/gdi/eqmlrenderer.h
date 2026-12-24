#ifndef __lib_gdi_eqmlrenderer_h
#define __lib_gdi_eqmlrenderer_h

#include <lib/gdi/gpixmap.h>

#include <string>

/*
 * In-process Qt Quick renderer for Enigma2.
 *
 * The public header deliberately contains no Qt types so it can be exposed
 * through Enigma2's SWIG wrapper without pulling Qt headers into SWIG.
 * All methods must be called from the Enigma2 GUI/main thread.
 */
class eQmlRenderer
{
public:
	eQmlRenderer();
	~eQmlRenderer();

	/*
	 * Start QML rendering into an offscreen OpenGL ES framebuffer and present
	 * the resulting frame through Enigma2's gMainDC/gPainter path.
	 * width/height <= 0 means use the current Enigma2 framebuffer size.
	 */
	/*
	 * With renderFirstFrame=false, start() only loads the QML (no
	 * render/readback); the caller sets properties and renders the
	 * populated first frame via processFrame(false).
	 */
	bool start(const std::string &qmlFile, int width = 0, int height = 0,
	           bool renderFirstFrame = true);

	/*
	 * Process Qt events, advance QML animations, render and present one
	 * frame. With submit=false the frame is only cached (for a later
	 * processFrame() call to blit), which lets callers render the first
	 * frame before their screen is shown and blit it immediately after
	 * the screen's first paint, instead of rendering at that point.
	 */
	bool processFrame(bool submit = true);

	/* Forward a Qt key event to the QML scene (Qt::Key_* numeric values). */
	void sendKeyPress(int key, int modifiers = 0);
	void sendKeyRelease(int key, int modifiers = 0);

	/*
	 * Read/write properties declared by the QML root object, so Python
	 * screens can pass data into QML (e.g. menu entry names) and read
	 * results back (e.g. the selected index) without a second source
	 * of truth in Python.
	 */
	bool setStringProperty(const std::string &name, const std::string &value);
	bool setIntProperty(const std::string &name, int value);
	int getIntProperty(const std::string &name, int defaultValue = 0) const;
	std::string getStringProperty(const std::string &name,
	                              const std::string &defaultValue = std::string()) const;

	/*
	 * The most recently rendered frame as a gPixmap (or null). Lets
	 * Python present frames through a regular ePixmap widget, so they
	 * are drawn inside Enigma2's own paint pass (no direct blit, no
	 * intermediate frame visible between paint and blit).
	 */
	void getPixmap(ePtr<gPixmap> &SWIG_OUTPUT);

	/*
	 * Render a rounded-rectangle outline (transparent interior, white
	 * border) with GLES into a small 32bpp gPixmap. Used for lightweight
	 * focus overlays that move without re-rendering the whole QML scene.
	 */
	void createBorderPixmap(ePtr<gPixmap> &SWIG_OUTPUT, int width, int height,
	                        int radius, int thickness);

	/* Monotonic counter, incremented whenever a new frame pixmap is
	 * built. Lets callers skip re-attaching an unchanged frame. */
	int frameSerial() const;

	void stop();
	bool isRunning() const;
	std::string lastError() const;

private:
	class Impl;
	Impl *m_impl;
};

#endif
