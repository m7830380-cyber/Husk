package android.graphics;
/** Its matrix is applied by RenderEffect.createColorFilterEffect; a paint with it draws unfiltered. */
public class ColorMatrixColorFilter extends ColorFilter {
    private final float[] mMatrix = new float[20];
    public ColorMatrixColorFilter(ColorMatrix m) { if (m != null) System.arraycopy(m.getArray(), 0, mMatrix, 0, 20); else identity(); }
    public ColorMatrixColorFilter(float[] a) { if (a != null && a.length >= 20) System.arraycopy(a, 0, mMatrix, 0, 20); else identity(); }
    private void identity() { java.util.Arrays.fill(mMatrix, 0); mMatrix[0] = mMatrix[6] = mMatrix[12] = mMatrix[18] = 1; }
    float[] huskMatrix() { return mMatrix.clone(); }
    public void getColorMatrix(ColorMatrix m) { if (m != null) m.set(mMatrix); }
    public void setColorMatrix(ColorMatrix m) { if (m != null) System.arraycopy(m.getArray(), 0, mMatrix, 0, 20); else identity(); }
    public void setColorMatrixArray(float[] a) { if (a != null && a.length >= 20) System.arraycopy(a, 0, mMatrix, 0, 20); else identity(); }
}
