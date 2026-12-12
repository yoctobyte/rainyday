/* vgsmoke (ticket 0120): a GLES2 context on EGL surfaceless, an FBO, a blue clear and a red triangle, read back.
   Through Mesa's virgl over vtest (GALLIUM_DRIVER=virpipe), it checks not-gpu on the host: tools/notgpu-test.sh */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
int main(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay d = gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, 0);
    if (!eglInitialize(d, 0, 0)) { printf("vgsmoke: no EGL\n"); return 1; }
    EGLint ca[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE }, n;
    EGLConfig c;
    eglChooseConfig(d, ca, &c, 1, &n);
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = eglCreateContext(d, n ? c : 0, EGL_NO_CONTEXT, xa);
    if (!x || !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, x)) { printf("vgsmoke: no context\n"); return 1; }
    printf("vgsmoke: renderer %s, version %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    GLuint fb, rb;
    glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA4, 64, 64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
    const char *vs = "attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}";
    const char *fs = "precision mediump float; void main(){gl_FragColor=vec4(1.0,0.0,0.0,1.0);}";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, 1, &vs, 0); glCompileShader(v); glShaderSource(f, 1, &fs, 0); glCompileShader(f);
    glAttachShader(p, v); glAttachShader(p, f); glBindAttribLocation(p, 0, "p"); glLinkProgram(p); glUseProgram(p);
    static const float t[] = { -0.8f, -0.8f, 0.8f, -0.8f, 0.0f, 0.8f };
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, t); glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    unsigned char mid[4], corner[4];
    glReadPixels(32, 30, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, mid);
    glReadPixels(1, 62, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
    printf("vgsmoke: middle %02x%02x%02x, corner %02x%02x%02x, error %x\n", mid[0], mid[1], mid[2], corner[0], corner[1], corner[2], glGetError());
    int ok = mid[0] > 200 && mid[2] < 50 && corner[2] > 200 && corner[0] < 50;
    printf("vgsmoke: %s\n", ok ? "ok" : "wrong");
    return !ok;
}
