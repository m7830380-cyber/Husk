package android.graphics;

/**
 * An AGSL shader. Husk translates its source to Metal and runs it on the GPU (husk-tl-agsl.c, husk-tl-agsl-metal.m), as a
 * paint's shader and as a RenderEffect (RenderEffect.createRuntimeShaderEffect). Uniforms and child shaders are kept natively,
 * and taken as they are when the shader is drawn or an effect is made from it, as on Android.
 */
public class RuntimeShader extends Shader {
    private final java.util.HashMap<String, Shader> mChildren = new java.util.HashMap<>();

    public RuntimeShader(String sksl) { mNative = husk.Gfx.rtNew(sksl == null ? "" : sksl); }
    RuntimeShader() { this((String) null); }

    private void uniform(String name, float[] v) { if (name != null && mNative != 0) husk.Gfx.rtUniform(mNative, name, v); }
    public void setFloatUniform(String name, float a) { uniform(name, new float[] { a }); }
    public void setFloatUniform(String name, float a, float b) { uniform(name, new float[] { a, b }); }
    public void setFloatUniform(String name, float a, float b, float c) { uniform(name, new float[] { a, b, c }); }
    public void setFloatUniform(String name, float a, float b, float c, float d) { uniform(name, new float[] { a, b, c, d }); }
    public void setFloatUniform(String name, float[] v) { if (v != null) uniform(name, v.clone()); }
    public void setIntUniform(String name, int a) { uniform(name, new float[] { a }); }
    public void setIntUniform(String name, int a, int b) { uniform(name, new float[] { a, b }); }
    public void setIntUniform(String name, int a, int b, int c) { uniform(name, new float[] { a, b, c }); }
    public void setIntUniform(String name, int a, int b, int c, int d) { uniform(name, new float[] { a, b, c, d }); }
    public void setIntUniform(String name, int[] v) {
        if (v == null) return;
        float[] f = new float[v.length];
        for (int i = 0; i < v.length; i++) f[i] = v[i];
        uniform(name, f);
    }
    public void setColorUniform(String name, int c) { uniform(name, new float[] { Color.red(c) / 255f, Color.green(c) / 255f, Color.blue(c) / 255f, Color.alpha(c) / 255f }); }
    public void setColorUniform(String name, long c) { setColorUniform(name, Color.toArgb(c)); }
    public void setColorUniform(String name, Color c) { if (c != null) setColorUniform(name, c.toArgb()); }
    public void setInputShader(String name, Shader s) {
        if (name == null) return;
        mChildren.put(name, s);
        if (mNative != 0) husk.Gfx.rtChild(mNative, name, s == null ? 0 : s.huskNative());
    }
    public void setInputBuffer(String name, BitmapShader s) { setInputShader(name, s); }
    public void setInputColorFilter(String name, ColorFilter f) {}
    public void setInputXfermode(String name, RuntimeXfermode x) {}
    public void setWorkingColorSpace(ColorSpace cs) {}
    protected long createNativeInstance(long p0, boolean p1) { return mNative; }
    protected long getNativeShaderBuilder() { return mNative; }
}
