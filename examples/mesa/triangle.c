/*
 * triangle.c - draw a triangle with Mesa's software renderer.
 *
 * EGL on the surfaceless platform, a 64x64 pbuffer, fixed-function GL.  The
 * GL entry points come from eglGetProcAddress, as they do when libGL is not
 * installed.  Prints the renderer and the number of green pixels, and exits
 * with 0 when the triangle was drawn.
 *
 * Built against Mesa's headers and run dynamically linked, by tools/mesa.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>

#define W 64
#define H 64

static void *gl_proc(const char *name)
{
	void *p = (void *)eglGetProcAddress(name);

	if (!p) {
		printf("mesa: missing %s\n", name);
		exit(1);
	}
	return p;
}

static const GLubyte *(*p_glGetString)(GLenum);
static void (*p_glViewport)(GLint, GLint, GLsizei, GLsizei);
static void (*p_glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
static void (*p_glClear)(GLbitfield);
static void (*p_glBegin)(GLenum);
static void (*p_glEnd)(void);
static void (*p_glColor3f)(GLfloat, GLfloat, GLfloat);
static void (*p_glVertex2f)(GLfloat, GLfloat);
static void (*p_glFinish)(void);
static void (*p_glPixelStorei)(GLenum, GLint);
static void (*p_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

static void load_gl(void)
{
	p_glGetString = gl_proc("glGetString");
	p_glViewport = gl_proc("glViewport");
	p_glClearColor = gl_proc("glClearColor");
	p_glClear = gl_proc("glClear");
	p_glBegin = gl_proc("glBegin");
	p_glEnd = gl_proc("glEnd");
	p_glColor3f = gl_proc("glColor3f");
	p_glVertex2f = gl_proc("glVertex2f");
	p_glFinish = gl_proc("glFinish");
	p_glPixelStorei = gl_proc("glPixelStorei");
	p_glReadPixels = gl_proc("glReadPixels");
}

static int fail(const char *what, EGLint err)
{
	printf("mesa: %s failed (egl error 0x%x)\n", what, (unsigned)err);
	return 1;
}

int main(void)
{
	EGLDisplay dpy;
	EGLConfig cfg;
	EGLSurface surf;
	EGLContext ctx;
	EGLint major, minor, n = 0;
	static unsigned char buf[W * H * 4];
	int green = 0;
	const EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
		EGL_NONE,
	};
	const EGLint pb_attr[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };

	dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (dpy == EGL_NO_DISPLAY)
		return fail("eglGetPlatformDisplay", eglGetError());
	if (!eglInitialize(dpy, &major, &minor))
		return fail("eglInitialize", eglGetError());
	printf("mesa: EGL %d.%d\n", (int)major, (int)minor);
	if (!eglBindAPI(EGL_OPENGL_API))
		return fail("eglBindAPI", eglGetError());
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n == 0)
		return fail("eglChooseConfig", eglGetError());
	surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
	if (surf == EGL_NO_SURFACE)
		return fail("eglCreatePbufferSurface", eglGetError());
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
	if (ctx == EGL_NO_CONTEXT)
		return fail("eglCreateContext", eglGetError());
	if (!eglMakeCurrent(dpy, surf, surf, ctx))
		return fail("eglMakeCurrent", eglGetError());

	load_gl();
	printf("mesa: %s / %s\n", (const char *)p_glGetString(GL_RENDERER),
	       (const char *)p_glGetString(GL_VERSION));

	p_glViewport(0, 0, W, H);
	p_glClearColor(0, 0, 0, 1);
	p_glClear(GL_COLOR_BUFFER_BIT);
	p_glBegin(GL_TRIANGLES);
	p_glColor3f(1, 0, 0); p_glVertex2f(-0.8f, -0.8f);
	p_glColor3f(0, 1, 0); p_glVertex2f( 0.8f, -0.8f);
	p_glColor3f(0, 0, 1); p_glVertex2f( 0.0f,  0.8f);
	p_glEnd();
	p_glFinish();
	p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
	p_glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, buf);
	for (int i = 0; i < W * H; i++)
		green += buf[i * 4 + 1] > 128;
	printf("mesa: green pixels %d\n", green);

	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(dpy, ctx);
	eglDestroySurface(dpy, surf);
	eglTerminate(dpy);
	return green > 100 ? 0 : 2;
}
