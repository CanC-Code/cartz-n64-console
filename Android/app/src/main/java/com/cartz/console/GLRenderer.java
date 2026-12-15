package com.cartz.console;

import android.content.Context;
import android.content.res.AssetManager;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.opengl.Matrix;
import android.os.SystemClock;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.nio.ShortBuffer;
import java.util.ArrayList;
import java.util.List;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

/**
 * 3D Console Lounge & CRT Television Renderer.
 * Renders an optional assets/models/n64_console.glb mesh alongside a detailed 3D N64 console,
 * virtual cartridge insertion animation, and CRT TV screen displaying the live N64 texture.
 */
public class GLRenderer implements GLSurfaceView.Renderer {
    private static final String TAG = "CartZ-3DScene";

    private final Context context;
    private final String assetDir;
    private final AssetManager mgr;

    private static boolean engineBooted = false;
    private boolean isSurfaceReady = false;
    private long mLastFrameMs = 0L;
    private int mFrameCount = 0;

    // Camera & scene animation state
    private volatile boolean mFocusTv = false;
    private volatile boolean mCartInserted = false;
    private volatile boolean mHasCartridge = false;
    private volatile float mCartInsertAnim = 0.0f; // 0 = hovering above slot, 1 = seated in slot
    private volatile String mLoadedGameTitle = "NO CART INSERTED";
    private volatile int mCartAccentRgb = 0xD93829;
    private float mTvFocusMix = 0.0f; // 0 = 3D console/TV view, 1 = zoomed into TV screen
    private float mIdlePhase = 0.0f;

    // GL resources
    private int mTvTextureId = 0;
    private int mProgram = 0;
    private int uMvpLoc = -1;
    private int uModelLoc = -1;
    private int uColorLoc = -1;
    private int uUseTexLoc = -1;
    private int uTexLoc = -1;
    private int aPosLoc = -1;
    private int aNormalLoc = -1;
    private int aTexLoc = -1;

    private int gSurfaceW = 1280;
    private int gSurfaceH = 720;

    // Unit cube & quad buffers
    private FloatBuffer mCubePos;
    private FloatBuffer mCubeNorm;
    private FloatBuffer mCubeTex;

    private FloatBuffer mTvScreenPos;
    private FloatBuffer mTvScreenNorm;
    private FloatBuffer mTvScreenTex;

    // Optional external .glb mesh buffers
    private FloatBuffer mGlbPos;
    private FloatBuffer mGlbNorm;
    private ShortBuffer mGlbIdx;
    private int mGlbIndexCount = 0;
    private boolean mHasGlbModel = false;

    private final float[] mProj = new float[16];
    private final float[] mView = new float[16];
    private final float[] mVp = new float[16];
    private final float[] mModel = new float[16];
    private final float[] mMvp = new float[16];

    private static final String VERT_SHADER =
        "uniform mat4 uMVP;\n" +
        "uniform mat4 uModel;\n" +
        "attribute vec3 aPos;\n" +
        "attribute vec3 aNormal;\n" +
        "attribute vec2 aTexCoord;\n" +
        "varying vec3 vNormal;\n" +
        "varying vec2 vTexCoord;\n" +
        "void main() {\n" +
        "  vNormal = normalize((uModel * vec4(aNormal, 0.0)).xyz);\n" +
        "  vTexCoord = aTexCoord;\n" +
        "  gl_Position = uMVP * vec4(aPos, 1.0);\n" +
        "}\n";

    private static final String FRAG_SHADER =
        "precision mediump float;\n" +
        "uniform vec4 uColor;\n" +
        "uniform int uUseTex;\n" +
        "uniform sampler2D uTex;\n" +
        "varying vec3 vNormal;\n" +
        "varying vec2 vTexCoord;\n" +
        "void main() {\n" +
        "  if (uUseTex == 1) {\n" +
        "    gl_FragColor = texture2D(uTex, vTexCoord);\n" +
        "  } else {\n" +
        "    vec3 L = normalize(vec3(0.45, 0.85, 0.55));\n" +
        "    float diff = max(dot(normalize(vNormal), L), 0.25);\n" +
        "    vec3 lit = uColor.rgb * (0.45 + 0.65 * diff);\n" +
        "    gl_FragColor = vec4(lit, uColor.a);\n" +
        "  }\n" +
        "}\n";

    private static final float[] CUBE_VERTS = {
        -0.5f,-0.5f, 0.5f,  0.5f,-0.5f, 0.5f,  0.5f, 0.5f, 0.5f,
        -0.5f,-0.5f, 0.5f,  0.5f, 0.5f, 0.5f, -0.5f, 0.5f, 0.5f,
         0.5f,-0.5f,-0.5f, -0.5f,-0.5f,-0.5f, -0.5f, 0.5f,-0.5f,
         0.5f,-0.5f,-0.5f, -0.5f, 0.5f,-0.5f,  0.5f, 0.5f,-0.5f,
        -0.5f,-0.5f,-0.5f, -0.5f,-0.5f, 0.5f, -0.5f, 0.5f, 0.5f,
        -0.5f,-0.5f,-0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f,-0.5f,
         0.5f,-0.5f, 0.5f,  0.5f,-0.5f,-0.5f,  0.5f, 0.5f,-0.5f,
         0.5f,-0.5f, 0.5f,  0.5f, 0.5f,-0.5f,  0.5f, 0.5f, 0.5f,
        -0.5f, 0.5f, 0.5f,  0.5f, 0.5f, 0.5f,  0.5f, 0.5f,-0.5f,
        -0.5f, 0.5f, 0.5f,  0.5f, 0.5f,-0.5f, -0.5f, 0.5f,-0.5f,
        -0.5f,-0.5f,-0.5f,  0.5f,-0.5f,-0.5f,  0.5f,-0.5f, 0.5f,
        -0.5f,-0.5f,-0.5f,  0.5f,-0.5f, 0.5f, -0.5f,-0.5f, 0.5f
    };

    private static final float[] CUBE_NORMS = {
         0f, 0f, 1f,  0f, 0f, 1f,  0f, 0f, 1f,  0f, 0f, 1f,  0f, 0f, 1f,  0f, 0f, 1f,
         0f, 0f,-1f,  0f, 0f,-1f,  0f, 0f,-1f,  0f, 0f,-1f,  0f, 0f,-1f,  0f, 0f,-1f,
        -1f, 0f, 0f, -1f, 0f, 0f, -1f, 0f, 0f, -1f, 0f, 0f, -1f, 0f, 0f, -1f, 0f, 0f,
         1f, 0f, 0f,  1f, 0f, 0f,  1f, 0f, 0f,  1f, 0f, 0f,  1f, 0f, 0f,  1f, 0f, 0f,
         0f, 1f, 0f,  0f, 1f, 0f,  0f, 1f, 0f,  0f, 1f, 0f,  0f, 1f, 0f,  0f, 1f, 0f,
         0f,-1f, 0f,  0f,-1f, 0f,  0f,-1f, 0f,  0f,-1f, 0f,  0f,-1f, 0f,  0f,-1f, 0f
    };

    private static final float[] QUAD_TEX = {
        0f, 1f,  1f, 1f,  1f, 0f,
        0f, 1f,  1f, 0f,  0f, 0f
    };

    private static final float[] TV_SCREEN_VERTS = {
        -0.5f, -0.5f, 0.0f,
         0.5f, -0.5f, 0.0f,
         0.5f,  0.5f, 0.0f,
        -0.5f, -0.5f, 0.0f,
         0.5f,  0.5f, 0.0f,
        -0.5f,  0.5f, 0.0f
    };

    private static final float[] TV_SCREEN_NORMS = {
        0f, 0f, 1f,  0f, 0f, 1f,  0f, 0f, 1f,
        0f, 0f, 1f,  0f, 0f, 1f,  0f, 0f, 1f
    };

    public GLRenderer(Context context, String assetDir, AssetManager mgr) {
        this.context = context;
        this.assetDir = assetDir;
        this.mgr = mgr;

        mCubePos = toFloatBuffer(CUBE_VERTS);
        mCubeNorm = toFloatBuffer(CUBE_NORMS);
        float[] allTex = new float[36 * 2];
        for (int f = 0; f < 6; f++) {
            System.arraycopy(QUAD_TEX, 0, allTex, f * 12, 12);
        }
        mCubeTex = toFloatBuffer(allTex);

        mTvScreenPos = toFloatBuffer(TV_SCREEN_VERTS);
        mTvScreenNorm = toFloatBuffer(TV_SCREEN_NORMS);
        mTvScreenTex = toFloatBuffer(QUAD_TEX);
    }

    private static FloatBuffer toFloatBuffer(float[] arr) {
        ByteBuffer bb = ByteBuffer.allocateDirect(arr.length * 4).order(ByteOrder.nativeOrder());
        FloatBuffer fb = bb.asFloatBuffer();
        fb.put(arr).position(0);
        return fb;
    }

    public void setCartridgeMetadata(String title, int accentRgb, boolean hasCartridge) {
        mHasCartridge = hasCartridge;
        if (title != null && !title.trim().isEmpty()) {
            mLoadedGameTitle = title.trim();
        } else {
            mLoadedGameTitle = "NO CART INSERTED";
        }
        mCartAccentRgb = accentRgb;
        if (!hasCartridge) {
            mCartInserted = false;
            mFocusTv = false;
        }
    }

    public void insertCartridgeAndFocusTv() {
        if (!mHasCartridge) return;
        mCartInserted = true;
        mFocusTv = true;
    }

    public void setFocusTv(boolean focusTv) {
        mFocusTv = focusTv;
    }

    public boolean isFocusTv() {
        return mFocusTv;
    }

    private int compileShader(int type, String src) {
        int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, src);
        GLES20.glCompileShader(s);
        int[] ok = new int[1];
        GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0);
        if (ok[0] == 0) {
            Log.e(TAG, "Shader error: " + GLES20.glGetShaderInfoLog(s));
            GLES20.glDeleteShader(s);
            return 0;
        }
        return s;
    }

    private void tryLoadGlbModel() {
        if (mgr == null) return;
        try (InputStream is = mgr.open("models/n64_console.glb")) {
            ByteArrayOutputStream baos = new ByteArrayOutputStream();
            byte[] buf = new byte[16384];
            int r;
            while ((r = is.read(buf)) > 0) baos.write(buf, 0, r);
            byte[] glb = baos.toByteArray();
            if (glb.length < 20) return;

            ByteBuffer bb = ByteBuffer.wrap(glb).order(ByteOrder.LITTLE_ENDIAN);
            int magic = bb.getInt();
            int version = bb.getInt();
            int length = bb.getInt();
            if (magic != 0x46546C67 || version < 2 || length <= 12) return;

            String jsonText = null;
            byte[] binChunk = null;
            while (bb.remaining() >= 8) {
                int chunkLen = bb.getInt();
                int chunkType = bb.getInt();
                if (chunkLen < 0 || chunkLen > bb.remaining()) break;
                byte[] chunkData = new byte[chunkLen];
                bb.get(chunkData);
                if (chunkType == 0x4E4F534A) {
                    jsonText = new String(chunkData, "UTF-8").trim();
                } else if (chunkType == 0x004E4942) {
                    binChunk = chunkData;
                }
            }
            if (jsonText == null || binChunk == null) return;

            JSONObject root = new JSONObject(jsonText);
            JSONArray meshes = root.optJSONArray("meshes");
            JSONArray accessors = root.optJSONArray("accessors");
            JSONArray bufferViews = root.optJSONArray("bufferViews");
            if (meshes == null || meshes.length() == 0 || accessors == null || bufferViews == null) return;

            JSONObject prim = meshes.getJSONObject(0).optJSONArray("primitives").getJSONObject(0);
            JSONObject attrs = prim.getJSONObject("attributes");
            int posAccIdx = attrs.getInt("POSITION");
            int normAccIdx = attrs.optInt("NORMAL", -1);
            int idxAccIdx = prim.optInt("indices", -1);

            float[] positions = readFloatAccessor(accessors.getJSONObject(posAccIdx), bufferViews, binChunk, 3);
            float[] normals = (normAccIdx >= 0)
                ? readFloatAccessor(accessors.getJSONObject(normAccIdx), bufferViews, binChunk, 3)
                : new float[positions.length];

            List<Short> idxList = new ArrayList<>();
            if (idxAccIdx >= 0) {
                JSONObject acc = accessors.getJSONObject(idxAccIdx);
                JSONObject bv = bufferViews.getJSONObject(acc.getInt("bufferView"));
                int count = acc.getInt("count");
                int compType = acc.getInt("componentType");
                int byteOffset = bv.optInt("byteOffset", 0) + acc.optInt("byteOffset", 0);
                ByteBuffer viewBb = ByteBuffer.wrap(binChunk, byteOffset, binChunk.length - byteOffset)
                    .order(ByteOrder.LITTLE_ENDIAN);
                for (int i = 0; i < count; i++) {
                    if (compType == 5123) {
                        idxList.add((short) (viewBb.getShort() & 0xFFFF));
                    } else if (compType == 5125) {
                        idxList.add((short) (viewBb.getInt() & 0xFFFF));
                    } else if (compType == 5121) {
                        idxList.add((short) (viewBb.get() & 0xFF));
                    }
                }
            } else {
                int vCount = positions.length / 3;
                for (int i = 0; i < vCount; i++) idxList.add((short) i);
            }

            if (positions.length >= 9 && !idxList.isEmpty()) {
                mGlbPos = toFloatBuffer(positions);
                mGlbNorm = toFloatBuffer(normals);
                ByteBuffer ibb = ByteBuffer.allocateDirect(idxList.size() * 2).order(ByteOrder.nativeOrder());
                ShortBuffer sb = ibb.asShortBuffer();
                for (short s : idxList) sb.put(s);
                sb.position(0);
                mGlbIdx = sb;
                mGlbIndexCount = idxList.size();
                mHasGlbModel = true;
                Log.i(TAG, "Loaded 3D GLB model: indices=" + mGlbIndexCount);
            }
        } catch (Exception e) {
            Log.i(TAG, "Using built-in 3D N64 console geometry (no assets/models/n64_console.glb)");
        }
    }

    private float[] readFloatAccessor(JSONObject acc, JSONArray bufferViews, byte[] binChunk, int numComps) throws Exception {
        JSONObject bv = bufferViews.getJSONObject(acc.getInt("bufferView"));
        int count = acc.getInt("count");
        int byteOffset = bv.optInt("byteOffset", 0) + acc.optInt("byteOffset", 0);
        int byteStride = bv.optInt("byteStride", numComps * 4);
        float[] out = new float[count * numComps];
        ByteBuffer bb = ByteBuffer.wrap(binChunk).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < count; i++) {
            int p = byteOffset + i * byteStride;
            for (int c = 0; c < numComps; c++) {
                out[i * numComps + c] = bb.getFloat(p + c * 4);
            }
        }
        return out;
    }

    private void setupScene() {
        int vs = compileShader(GLES20.GL_VERTEX_SHADER, VERT_SHADER);
        int fs = compileShader(GLES20.GL_FRAGMENT_SHADER, FRAG_SHADER);
        if (vs == 0 || fs == 0) return;

        mProgram = GLES20.glCreateProgram();
        GLES20.glAttachShader(mProgram, vs);
        GLES20.glAttachShader(mProgram, fs);
        GLES20.glLinkProgram(mProgram);

        uMvpLoc = GLES20.glGetUniformLocation(mProgram, "uMVP");
        uModelLoc = GLES20.glGetUniformLocation(mProgram, "uModel");
        uColorLoc = GLES20.glGetUniformLocation(mProgram, "uColor");
        uUseTexLoc = GLES20.glGetUniformLocation(mProgram, "uUseTex");
        uTexLoc = GLES20.glGetUniformLocation(mProgram, "uTex");
        aPosLoc = GLES20.glGetAttribLocation(mProgram, "aPos");
        aNormalLoc = GLES20.glGetAttribLocation(mProgram, "aNormal");
        aTexLoc = GLES20.glGetAttribLocation(mProgram, "aTexCoord");

        int[] tex = new int[1];
        GLES20.glGenTextures(1, tex, 0);
        mTvTextureId = tex[0];
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, mTvTextureId);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE);
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE);

        ByteBuffer initTex = ByteBuffer.allocateDirect(4 * 4 * 4).order(ByteOrder.nativeOrder());
        for (int i = 0; i < 16; i++) {
            initTex.put((byte) 0x14).put((byte) 0x1E).put((byte) 0x30).put((byte) 0xFF);
        }
        initTex.position(0);
        GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, 4, 4, 0,
            GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, initTex);

        tryLoadGlbModel();
        GLES20.glEnable(GLES20.GL_DEPTH_TEST);
    }

    @Override
    public void onSurfaceCreated(GL10 gl, EGLConfig config) {
        GLES20.glClearColor(0.05f, 0.06f, 0.09f, 1.0f);
        setupScene();
    }

    @Override
    public void onSurfaceChanged(GL10 gl, int width, int height) {
        gSurfaceW = Math.max(1, width);
        gSurfaceH = Math.max(1, height);
        GLES20.glViewport(0, 0, gSurfaceW, gSurfaceH);
        float aspect = (float) gSurfaceW / (float) gSurfaceH;
        Matrix.perspectiveM(mProj, 0, 48.0f, aspect, 0.1f, 80.0f);
        NativeBridge.surfaceReady(gSurfaceW, gSurfaceH);
        isSurfaceReady = true;

        if (!engineBooted) {
            engineBooted = true;
            new Thread(() -> {
                Log.i(TAG, "Booting native engine — assetDir=" + assetDir);
                NativeBridge.nativeGameBoot(assetDir, mgr);
            }, "GameBoot").start();
        }
    }

    private void drawCube(float tx, float ty, float tz, float rotY, float sx, float sy, float sz,
                         float r, float g, float b, float a) {
        Matrix.setIdentityM(mModel, 0);
        Matrix.translateM(mModel, 0, tx, ty, tz);
        if (rotY != 0.0f) Matrix.rotateM(mModel, 0, rotY, 0f, 1f, 0f);
        Matrix.scaleM(mModel, 0, sx, sy, sz);
        Matrix.multiplyMM(mMvp, 0, mVp, 0, mModel, 0);

        GLES20.glUniformMatrix4fv(uModelLoc, 1, false, mModel, 0);
        GLES20.glUniformMatrix4fv(uMvpLoc, 1, false, mMvp, 0);
        GLES20.glUniform4f(uColorLoc, r, g, b, a);
        GLES20.glUniform1i(uUseTexLoc, 0);

        GLES20.glVertexAttribPointer(aPosLoc, 3, GLES20.GL_FLOAT, false, 0, mCubePos);
        GLES20.glEnableVertexAttribArray(aPosLoc);
        GLES20.glVertexAttribPointer(aNormalLoc, 3, GLES20.GL_FLOAT, false, 0, mCubeNorm);
        GLES20.glEnableVertexAttribArray(aNormalLoc);
        GLES20.glVertexAttribPointer(aTexLoc, 2, GLES20.GL_FLOAT, false, 0, mCubeTex);
        GLES20.glEnableVertexAttribArray(aTexLoc);

        GLES20.glDrawArrays(GLES20.GL_TRIANGLES, 0, 36);
    }

    private void drawTvScreen(float tx, float ty, float tz, float sx, float sy) {
        Matrix.setIdentityM(mModel, 0);
        Matrix.translateM(mModel, 0, tx, ty, tz);
        Matrix.scaleM(mModel, 0, sx, sy, 1.0f);
        Matrix.multiplyMM(mMvp, 0, mVp, 0, mModel, 0);

        GLES20.glUniformMatrix4fv(uModelLoc, 1, false, mModel, 0);
        GLES20.glUniformMatrix4fv(uMvpLoc, 1, false, mMvp, 0);
        GLES20.glUniform4f(uColorLoc, 1f, 1f, 1f, 1f);
        GLES20.glUniform1i(uUseTexLoc, 1);

        GLES20.glActiveTexture(GLES20.GL_TEXTURE0);
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, mTvTextureId);
        GLES20.glUniform1i(uTexLoc, 0);

        GLES20.glVertexAttribPointer(aPosLoc, 3, GLES20.GL_FLOAT, false, 0, mTvScreenPos);
        GLES20.glEnableVertexAttribArray(aPosLoc);
        GLES20.glVertexAttribPointer(aNormalLoc, 3, GLES20.GL_FLOAT, false, 0, mTvScreenNorm);
        GLES20.glEnableVertexAttribArray(aNormalLoc);
        GLES20.glVertexAttribPointer(aTexLoc, 2, GLES20.GL_FLOAT, false, 0, mTvScreenTex);
        GLES20.glEnableVertexAttribArray(aTexLoc);

        GLES20.glDrawArrays(GLES20.GL_TRIANGLES, 0, 6);
    }

    private void drawOptionalGlb(float tx, float ty, float tz, float scale) {
        if (!mHasGlbModel || mGlbPos == null || mGlbIdx == null || mGlbIndexCount <= 0) return;
        Matrix.setIdentityM(mModel, 0);
        Matrix.translateM(mModel, 0, tx, ty, tz);
        Matrix.scaleM(mModel, 0, scale, scale, scale);
        Matrix.multiplyMM(mMvp, 0, mVp, 0, mModel, 0);

        GLES20.glUniformMatrix4fv(uModelLoc, 1, false, mModel, 0);
        GLES20.glUniformMatrix4fv(uMvpLoc, 1, false, mMvp, 0);
        GLES20.glUniform4f(uColorLoc, 0.36f, 0.38f, 0.44f, 1.0f);
        GLES20.glUniform1i(uUseTexLoc, 0);

        GLES20.glVertexAttribPointer(aPosLoc, 3, GLES20.GL_FLOAT, false, 0, mGlbPos);
        GLES20.glEnableVertexAttribArray(aPosLoc);
        GLES20.glVertexAttribPointer(aNormalLoc, 3, GLES20.GL_FLOAT, false, 0, mGlbNorm);
        GLES20.glEnableVertexAttribArray(aNormalLoc);
        GLES20.glVertexAttribPointer(aTexLoc, 2, GLES20.GL_FLOAT, false, 0, mCubeTex);
        GLES20.glEnableVertexAttribArray(aTexLoc);

        GLES20.glDrawElements(GLES20.GL_TRIANGLES, mGlbIndexCount, GLES20.GL_UNSIGNED_SHORT, mGlbIdx);
    }

    @Override
    public void onDrawFrame(GL10 gl) {
        long nowMs = SystemClock.uptimeMillis();
        long since = nowMs - mLastFrameMs;
        if (since < 33L) {
            try { Thread.sleep(33L - since); } catch (InterruptedException ignored) {}
        }
        mLastFrameMs = SystemClock.uptimeMillis();
        mFrameCount++;
        mIdlePhase += 0.04f;

        if (isSurfaceReady) {
            try {
                NativeBridge.updateTexture(mTvTextureId);
            } catch (Throwable t) {
                Log.e(TAG, "updateTexture error: " + t.getMessage());
            }
        }

        float targetInsert = mCartInserted ? 1.0f : 0.0f;
        mCartInsertAnim += (targetInsert - mCartInsertAnim) * 0.16f;

        float targetTv = (mFocusTv && mCartInsertAnim > 0.72f) ? 1.0f : 0.0f;
        mTvFocusMix += (targetTv - mTvFocusMix) * 0.12f;

        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT | GLES20.GL_DEPTH_BUFFER_BIT);
        GLES20.glUseProgram(mProgram);

        float camX = 0.0f;
        float camY = (1.0f - mTvFocusMix) * 2.15f + mTvFocusMix * 1.45f;
        float camZ = (1.0f - mTvFocusMix) * 7.6f + mTvFocusMix * 2.50f;

        float lookX = 0.0f;
        float lookY = (1.0f - mTvFocusMix) * 0.55f + mTvFocusMix * 1.45f;
        float lookZ = (1.0f - mTvFocusMix) * (-1.1f) + mTvFocusMix * (-2.6f);

        Matrix.setLookAtM(mView, 0, camX, camY, camZ, lookX, lookY, lookZ, 0f, 1f, 0f);
        Matrix.multiplyMM(mVp, 0, mProj, 0, mView, 0);

        // Lounge desk/floor & CRT TV housing + speaker grille + screen
        drawCube(0f, -1.15f, -0.8f, 0f, 15f, 0.25f, 11f, 0.12f, 0.13f, 0.17f, 1f);
        drawCube(0f, -0.96f, 1.1f, 0f, 3.3f, 0.10f, 2.5f, 0.19f, 0.21f, 0.26f, 1f);
        drawCube(0f, 1.45f, -2.95f, 0f, 4.7f, 3.25f, 1.5f, 0.23f, 0.22f, 0.21f, 1f);
        drawCube(2.05f, 1.45f, -2.16f, 0f, 0.42f, 2.55f, 0.08f, 0.15f, 0.15f, 0.16f, 1f);
        drawTvScreen(0f, 1.45f, -2.18f, 3.6f, 2.55f);

        // N64 Console body, cartridge slot collar, 4 controller port recesses, power LED & GLB mesh
        drawCube(0f, -0.55f, 1.1f, 0f, 2.56f, 0.72f, 2.04f, 0.34f, 0.36f, 0.42f, 1f);
        drawCube(0f, -0.16f, 1.1f, 0f, 1.18f, 0.12f, 0.68f, 0.15f, 0.16f, 0.19f, 1f);
        for (int p = 0; p < 4; p++) {
            float px = -0.66f + p * 0.44f;
            drawCube(px, -0.58f, 2.13f, 0f, 0.32f, 0.22f, 0.06f, 0.14f, 0.15f, 0.18f, 1f);
        }
        float ledG = (mHasCartridge && mCartInserted) ? 0.14f : 0.03f;
        drawCube(-0.98f, -0.34f, 2.13f, 0f, 0.15f, 0.12f, 0.07f, 0.96f, ledG, 0.08f, 1f);
        drawOptionalGlb(0f, -0.18f, 1.1f, 0.65f);

        // Virtual Cartridge when a ROM is selected: hovers above slot until inserted, then seats inside
        if (mHasCartridge) {
            float hoverY = 1.12f + 0.09f * (float) Math.sin(mIdlePhase);
            float seatedY = 0.28f;
            float cartY = hoverY + (seatedY - hoverY) * mCartInsertAnim;
            float cartZ = 1.1f;
            float cartRot = (1.0f - mCartInsertAnim) * (12.0f * (float) Math.sin(mIdlePhase * 0.7f));

            float cr = ((mCartAccentRgb >> 16) & 0xFF) / 255.0f;
            float cg = ((mCartAccentRgb >> 8) & 0xFF) / 255.0f;
            float cb = (mCartAccentRgb & 0xFF) / 255.0f;

            drawCube(0f, cartY, cartZ, cartRot, 0.92f, 0.78f, 0.26f, 0.30f, 0.31f, 0.36f, 1f);
            drawCube(0f, cartY + 0.05f, cartZ + 0.14f, cartRot, 0.70f, 0.44f, 0.03f, cr, cg, cb, 1f);
        }

        GLES20.glDisableVertexAttribArray(aPosLoc);
        GLES20.glDisableVertexAttribArray(aNormalLoc);
        GLES20.glDisableVertexAttribArray(aTexLoc);
        GLES20.glFinish();
    }
}
