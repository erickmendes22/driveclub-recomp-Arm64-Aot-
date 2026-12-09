package org.driveclub.port;

/** Gravity-vector steering, independent of Android sensor delivery and display lifecycle. */
final class TiltMath {
    private TiltMath() {}
    private static float horizontal(float x, float y, int rotation) {
        switch (rotation) {
            case 1: return y;
            case 2: return -x;
            case 3: return -y;
            default: return x;
        }
    }
    private static float vertical(float x, float y, int rotation) {
        switch (rotation) {
            case 1: return -x;
            case 2: return -y;
            case 3: return x;
            default: return y;
        }
    }
    static boolean valid(float x, float y, float z) {
        float magnitude = x*x + y*y + z*z;
        return Float.isFinite(magnitude) && magnitude >= 16f && magnitude <= 225f;
    }
    static boolean neutralUsable(float x, float y, float z, int rotation) {
        return valid(x, y, z) && Math.hypot(vertical(x, y, rotation), z) >= 2.5;
    }
    /** Signed angle in the plane spanned by screen X and the neutral gravity vector.
     * The perpendicular component of a pitch change is deliberately ignored. */
    static float relativeAngle(float nx, float ny, float nz, float x, float y, float z, int rotation) {
        double nh = horizontal(nx, ny, rotation), nv = vertical(nx, ny, rotation);
        double h = horizontal(x, y, rotation), v = vertical(x, y, rotation);
        double perpendicular = Math.hypot(nv, nz);
        if (perpendicular < 2.5 || !valid(x, y, z)) return Float.NaN;
        double along = (v * nv + z * nz) / perpendicular;
        if (Math.hypot(h, along) < 2.5) return Float.NaN;
        // Positive screen-horizontal gravity is positive guest steering. This
        // corrects the reversed mapping in the original Android tilt mode.
        return (float)Math.toDegrees(Math.atan2(h * perpendicular - nh * along,
                                               h * nh + along * perpendicular));
    }
    static float steering(float angle, int sensitivity) {
        if (!Float.isFinite(angle)) return 0f;
        float fullTurn = sensitivity == 0 ? 38f : sensitivity == 2 ? 19f : 28f;
        float magnitude = Math.max(0f, Math.min(1f, (Math.abs(angle) - 2.5f) / (fullTurn - 2.5f)));
        return magnitude == 0 ? 0f : Math.copySign(magnitude, angle);
    }
}
