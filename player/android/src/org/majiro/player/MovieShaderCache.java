package org.majiro.player;

import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.GLES20;
import java.io.IOException;

/** Programs are reusable only while the same external EGL context is current. */
final class MovieShaderCache {
    static final class Program {
        final int id, position, texture, transform, sampler;
        Program(int id, int position, int texture, int transform, int sampler) {
            this.id = id;
            this.position = position;
            this.texture = texture;
            this.transform = transform;
            this.sampler = sampler;
        }
    }
    private static final class Entry {
        final long display, context, shareEpoch;
        final Program program;
        Entry(long display, long context, long shareEpoch, Program program) {
            this.display = display;
            this.context = context;
            this.shareEpoch = shareEpoch;
            this.program = program;
        }
    }
    private static Entry cached;
    private static long compilations, hits;

    private static int shader(int type, String source) throws IOException {
        int value = GLES20.glCreateShader(type);
        GLES20.glShaderSource(value, source);
        GLES20.glCompileShader(value);
        int[] ok = new int[1];
        GLES20.glGetShaderiv(value, GLES20.GL_COMPILE_STATUS, ok, 0);
        if (ok[0] == 0) {
            String error = GLES20.glGetShaderInfoLog(value);
            GLES20.glDeleteShader(value);
            throw new IOException("movie shader: " + error);
        }
        return value;
    }

    static Program compile() throws IOException {
        int vertex = shader(GLES20.GL_VERTEX_SHADER,
            "attribute vec2 p;attribute vec2 t;uniform mat4 m;varying vec2 uv;"
            + "void main(){gl_Position=vec4(p,0.,1.);uv=(m*vec4(t,0.,1.)).xy;}");
        int fragment = 0;
        int program = 0;
        try {
            fragment = shader(GLES20.GL_FRAGMENT_SHADER,
                "#extension GL_OES_EGL_image_external : require\nprecision mediump float;"
                + "varying vec2 uv;uniform samplerExternalOES s;void main(){gl_FragColor=texture2D(s,uv);}");
            program = GLES20.glCreateProgram();
            GLES20.glAttachShader(program, vertex);
            GLES20.glAttachShader(program, fragment);
            GLES20.glLinkProgram(program);
            int[] linked = new int[1];
            GLES20.glGetProgramiv(program, GLES20.GL_LINK_STATUS, linked, 0);
            if (linked[0] == 0) throw new IOException("movie GL program link");
            Program result = new Program(program,
                GLES20.glGetAttribLocation(program, "p"),
                GLES20.glGetAttribLocation(program, "t"),
                GLES20.glGetUniformLocation(program, "m"),
                GLES20.glGetUniformLocation(program, "s"));
            program = 0;
            ++compilations;
            return result;
        } finally {
            GLES20.glDeleteShader(vertex);
            if (fragment != 0) GLES20.glDeleteShader(fragment);
            if (program != 0) GLES20.glDeleteProgram(program);
        }
    }

    static synchronized Program acquire(EGLDisplay display, EGLContext context, long shareEpoch) throws IOException {
        // For legacy libraries or detached producers the caller owns this program.
        if (shareEpoch == 0) return compile();
        long displayHandle = display.getNativeHandle();
        long contextHandle = context.getNativeHandle();
        if (cached != null && cached.shareEpoch == shareEpoch
            && cached.display == displayHandle && cached.context == contextHandle
            && GLES20.glIsProgram(cached.program.id)) {
            ++hits;
            return cached.program;
        }
        Program program = compile();
        cached = new Entry(displayHandle, contextHandle, shareEpoch, program);
        return program;
    }

    static synchronized long compilations() { return compilations; }
    static synchronized long hits() { return hits; }
    private MovieShaderCache() {}
}
