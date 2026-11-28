package android.graphics;

/**
 * An effect a RenderNode's content is drawn through (RenderNode.setRenderEffect, View.setRenderEffect): blur, colour filter,
 * offset, runtime shaders (AGSL, on the GPU) and chains of them are applied by Husk's renderer (husk-tl-dvm-graphics.c) to the
 * node's content in a layer of its size, as HWUI does. A shader, bitmap or blend effect passes its input through as it is.
 */
public final class RenderEffect {
    private static final int BLUR = 0, CMATRIX = 1, CMODE = 2, OFFSET = 3, CHAIN = 4, NONE = 5;
    final long mNative;

    private RenderEffect(int kind, float a, float b, int i, int mode, RenderEffect in, RenderEffect in2, float[] m) {
        mNative = husk.Gfx.fxNew(kind, a, b, i, mode, in == null ? 0 : in.mNative, in2 == null ? 0 : in2.mNative, m);
    }
    @Override protected void finalize() throws Throwable { husk.Gfx.fxFree(mNative); super.finalize(); }
    long huskNative() { return mNative; }

    public static RenderEffect createBlurEffect(float radiusX, float radiusY, RenderEffect input, Shader.TileMode edge) {
        return new RenderEffect(BLUR, radiusX, radiusY, edge == null ? 0 : edge.ordinal(), 0, input, null, null);
    }
    public static RenderEffect createBlurEffect(float radiusX, float radiusY, Shader.TileMode edge) { return createBlurEffect(radiusX, radiusY, null, edge); }
    public static RenderEffect createOffsetEffect(float dx, float dy) { return createOffsetEffect(dx, dy, null); }
    public static RenderEffect createOffsetEffect(float dx, float dy, RenderEffect input) { return new RenderEffect(OFFSET, dx, dy, 0, 0, input, null, null); }
    public static RenderEffect createChainEffect(RenderEffect outer, RenderEffect inner) { return new RenderEffect(CHAIN, 0, 0, 0, 0, outer, inner, null); }
    public static RenderEffect createColorFilterEffect(ColorFilter filter) { return createColorFilterEffect(filter, null); }
    public static RenderEffect createColorFilterEffect(ColorFilter filter, RenderEffect input) {
        if (filter instanceof ColorMatrixColorFilter) return new RenderEffect(CMATRIX, 0, 0, 0, 0, input, null, ((ColorMatrixColorFilter) filter).huskMatrix());
        if (filter != null && filter.mode >= 0) return new RenderEffect(CMODE, 0, 0, filter.color, filter.mode, input, null, null);
        return new RenderEffect(NONE, 0, 0, 0, 0, input, null, null);
    }
    public static RenderEffect createBitmapEffect(Bitmap bitmap) { return new RenderEffect(NONE, 0, 0, 0, 0, null, null, null); }
    public static RenderEffect createBitmapEffect(Bitmap bitmap, Rect src, Rect dst) { return createBitmapEffect(bitmap); }
    public static RenderEffect createBlendModeEffect(RenderEffect dst, RenderEffect src, BlendMode mode) { return new RenderEffect(NONE, 0, 0, 0, 0, dst, null, null); }
    private RenderEffect(long n) { mNative = n; }
    /** The shader as it is now (its uniforms and children), run over the node's content, which it reads as uniformShaderName */
    public static RenderEffect createRuntimeShaderEffect(RuntimeShader shader, String uniformShaderName) {
        if (shader == null || shader.huskNative() == 0) return new RenderEffect(NONE, 0, 0, 0, 0, null, null, null);
        return new RenderEffect(husk.Gfx.fxRuntime(shader.huskNative(), uniformShaderName));
    }
    public static RenderEffect createShaderEffect(Shader shader) { return new RenderEffect(NONE, 0, 0, 0, 0, null, null, null); }
}
