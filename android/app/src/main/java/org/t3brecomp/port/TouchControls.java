package org.t3brecomp.port;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.util.AttributeSet;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

import org.json.JSONObject;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Transparent, fullscreen touch overlay providing virtual PSP controls.
 * Dispatches input changes to libmain.so via nativeTouch().
 */
public class TouchControls extends View {

    public static native void nativeTouch(int buttons, int lx, int ly);
    public static native void nativeTouchCam(float dxDp, float dyDp, int reset);

    public static final int BTN_SELECT   = 0x0001;
    public static final int BTN_START    = 0x0008;
    public static final int BTN_UP       = 0x0010;
    public static final int BTN_RIGHT    = 0x0020;
    public static final int BTN_DOWN     = 0x0040;
    public static final int BTN_LEFT     = 0x0080;
    public static final int BTN_L        = 0x0100;
    public static final int BTN_R        = 0x0200;
    public static final int BTN_TRIANGLE = 0x1000;
    public static final int BTN_CIRCLE   = 0x2000;
    public static final int BTN_CROSS    = 0x4000;
    public static final int BTN_SQUARE   = 0x8000;
    public static final int BTN_MENU     = 0x80000000;

    // Editable layout item IDs
    public static final String ITEM_DPAD   = "dpad";
    public static final String ITEM_FACE   = "face";
    public static final String ITEM_L      = "l";
    public static final String ITEM_R      = "r";
    public static final String ITEM_SELECT = "select";
    public static final String ITEM_START  = "start";
    public static final String ITEM_ANALOG = "analog";
    public static final String ITEM_MENU   = "menu";
    public static final String[] ITEM_IDS = {
            ITEM_DPAD, ITEM_FACE, ITEM_L, ITEM_R, ITEM_SELECT, ITEM_START, ITEM_ANALOG, ITEM_MENU
    };

    private static final float MIN_ITEM_SCALE = 0.5f;
    private static final float MAX_ITEM_SCALE = 2.0f;

    private static final class ItemLayout {
        boolean hasPos = false;
        float cxFrac = 0f;
        float cyFrac = 0f;
        float scale = 1.0f;
        // Computed pixel center and half-extents from last updateLayout()
        float cx = 0f;
        float cy = 0f;
        float halfW = 0f;
        float halfH = 0f;
    }

    private final Map<String, ItemLayout> mItemLayouts = new LinkedHashMap<>();
    private boolean mEditMode = false;
    private float mAnalogScale = 1.0f;

    // Paints
    private final Paint mNormalFillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mNormalStrokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mPressedFillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mPressedStrokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Paint mRestBaseFillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mRestBaseStrokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mRestPinFillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mRestPinStrokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final Paint mTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mArrowPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mSymbolPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mMenuLinePaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    // Multi-touch tracking
    private final int[] mPointerButton = new int[32];
    private int mAnalogPointerId = -1;
    private boolean mAnalogActive = false;

    // Camera swipe / double-tap (R3) tracking on the right side of the screen
    private int mCamPointerId = -1;
    private float mCamLastX = 0f;
    private float mCamLastY = 0f;
    private float mCamDownX = 0f;
    private float mCamDownY = 0f;
    private long mCamDownTime = 0L;
    private float mCamMaxMoveDp = 0f;
    private long mLastCamTapTime = -1L;
    private float mLastCamTapX = 0f;
    private float mLastCamTapY = 0f;

    // D-pad group bounds for 8-way sector hit-testing
    private float mDpadCenterX = 0f;
    private float mDpadCenterY = 0f;
    private float mDpadGroupRadius = 0f;
    private float mDpadDeadRadius = 0f;

    private float mAnalogCenterX = 0f;
    private float mAnalogCenterY = 0f;
    private float mAnalogCurrentX = 0f;
    private float mAnalogCurrentY = 0f;

    // Default rest analog position
    private float mDefaultAnalogX = 0f;
    private float mDefaultAnalogY = 0f;
    private float mAnalogRadius = 0f;
    private float mAnalogPinRadius = 0f;

    // Analog zone bounds
    private float mAnalogZoneLeft = 0f;
    private float mAnalogZoneRight = 0f;
    private float mAnalogZoneTop = 0f;
    private float mAnalogZoneBottom = 0f;

    // Scaling
    private float mDp = 1.0f;
    private float mUserScale = 1.0f;   // settings panel: on-screen controls size

    /** Size multiplier from the settings panel (0.7 .. 1.5). */
    public void setUserScale(float s) {
        s = Math.max(0.5f, Math.min(2.0f, s));
        if (s == mUserScale) return;
        mUserScale = s;
        if (getWidth() > 0 && getHeight() > 0) updateLayout(getWidth(), getHeight());
        invalidate();
    }

    // Last dispatched state
    private int mLastButtons = 0;
    private int mLastLx = -1;
    private int mLastLy = -1;

    // Buttons
    private final CircleButton mBtnUp = new CircleButton(BTN_UP, 1);
    private final CircleButton mBtnDown = new CircleButton(BTN_DOWN, 2);
    private final CircleButton mBtnLeft = new CircleButton(BTN_LEFT, 3);
    private final CircleButton mBtnRight = new CircleButton(BTN_RIGHT, 4);

    private final CircleButton mBtnTriangle = new CircleButton(BTN_TRIANGLE, 5);
    private final CircleButton mBtnCircle = new CircleButton(BTN_CIRCLE, 6);
    private final CircleButton mBtnCross = new CircleButton(BTN_CROSS, 7);
    private final CircleButton mBtnSquare = new CircleButton(BTN_SQUARE, 8);

    private final CircleButton mBtnMenu = new CircleButton(BTN_MENU, 9);

    private final RectButton mBtnL = new RectButton(BTN_L, "L", 18f);
    private final RectButton mBtnR = new RectButton(BTN_R, "R", 18f);
    private final RectButton mBtnSelect = new RectButton(BTN_SELECT, "SELECT", 10.5f);
    private final RectButton mBtnStart = new RectButton(BTN_START, "START", 10.5f);

    private final List<Button> mButtons = new ArrayList<>();

    public TouchControls(Context context) {
        super(context);
        init();
    }

    public TouchControls(Context context, AttributeSet attrs) {
        super(context, attrs);
        init();
    }

    public TouchControls(Context context, AttributeSet attrs, int defStyleAttr) {
        super(context, attrs, defStyleAttr);
        init();
    }

    private void init() {
        setHapticFeedbackEnabled(true);

        mNormalFillPaint.setStyle(Paint.Style.FILL);
        mNormalFillPaint.setColor(Color.argb(51, 255, 255, 255)); // ~20% alpha

        mNormalStrokePaint.setStyle(Paint.Style.STROKE);
        mNormalStrokePaint.setColor(Color.argb(115, 255, 255, 255)); // ~45% alpha

        mPressedFillPaint.setStyle(Paint.Style.FILL);
        mPressedFillPaint.setColor(Color.argb(115, 255, 255, 255)); // ~45% alpha

        mPressedStrokePaint.setStyle(Paint.Style.STROKE);
        mPressedStrokePaint.setColor(Color.argb(204, 255, 255, 255)); // ~80% alpha

        mRestBaseFillPaint.setStyle(Paint.Style.FILL);
        mRestBaseFillPaint.setColor(Color.argb(25, 255, 255, 255)); // ~10% alpha

        mRestBaseStrokePaint.setStyle(Paint.Style.STROKE);
        mRestBaseStrokePaint.setColor(Color.argb(64, 255, 255, 255)); // ~25% alpha

        mRestPinFillPaint.setStyle(Paint.Style.FILL);
        mRestPinFillPaint.setColor(Color.argb(35, 255, 255, 255));

        mRestPinStrokePaint.setStyle(Paint.Style.STROKE);
        mRestPinStrokePaint.setColor(Color.argb(76, 255, 255, 255));

        mTextPaint.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
        mTextPaint.setTextAlign(Paint.Align.CENTER);

        mArrowPaint.setStyle(Paint.Style.FILL);

        mSymbolPaint.setStyle(Paint.Style.STROKE);
        mSymbolPaint.setStrokeCap(Paint.Cap.ROUND);
        mSymbolPaint.setStrokeJoin(Paint.Join.ROUND);

        mMenuLinePaint.setStyle(Paint.Style.STROKE);
        mMenuLinePaint.setStrokeCap(Paint.Cap.ROUND);

        mButtons.add(mBtnUp);
        mButtons.add(mBtnDown);
        mButtons.add(mBtnLeft);
        mButtons.add(mBtnRight);
        mButtons.add(mBtnTriangle);
        mButtons.add(mBtnCircle);
        mButtons.add(mBtnCross);
        mButtons.add(mBtnSquare);
        mButtons.add(mBtnMenu);
        mButtons.add(mBtnL);
        mButtons.add(mBtnR);
        mButtons.add(mBtnSelect);
        mButtons.add(mBtnStart);

        for (String id : ITEM_IDS) {
            mItemLayouts.put(id, new ItemLayout());
        }
    }

    // ---------------------------------------------------------------- layout customization API

    public void setEditMode(boolean editMode) {
        if (mEditMode == editMode) return;
        if (editMode) {
            resetTouches();
            mEditMode = true;
        } else {
            mEditMode = false;
            resetTouches();
        }
        invalidate();
    }

    public boolean isEditMode() {
        return mEditMode;
    }

    public void loadLayoutJson(String json) {
        for (ItemLayout il : mItemLayouts.values()) {
            il.hasPos = false;
            il.cxFrac = 0f;
            il.cyFrac = 0f;
            il.scale = 1.0f;
        }
        if (json != null && !json.isEmpty()) {
            try {
                JSONObject root = new JSONObject(json);
                for (String id : ITEM_IDS) {
                    JSONObject obj = root.optJSONObject(id);
                    if (obj == null) continue;
                    ItemLayout il = mItemLayouts.get(id);
                    if (obj.has("x") && obj.has("y")) {
                        double x = obj.optDouble("x", Double.NaN);
                        double y = obj.optDouble("y", Double.NaN);
                        if (!Double.isNaN(x) && !Double.isInfinite(x) && !Double.isNaN(y) && !Double.isInfinite(y)) {
                            il.hasPos = true;
                            il.cxFrac = Math.max(0f, Math.min(1f, (float) x));
                            il.cyFrac = Math.max(0f, Math.min(1f, (float) y));
                        }
                    }
                    double s = obj.optDouble("s", 1.0);
                    if (!Double.isNaN(s) && !Double.isInfinite(s)) {
                        il.scale = clampItemScale((float) s);
                    }
                }
            } catch (Exception ignored) { }
        }
        if (getWidth() > 0 && getHeight() > 0) updateLayout(getWidth(), getHeight());
        invalidate();
    }

    public String saveLayoutJson() {
        JSONObject root = new JSONObject();
        try {
            for (String id : ITEM_IDS) {
                ItemLayout il = mItemLayouts.get(id);
                if (!il.hasPos && Math.abs(il.scale - 1.0f) < 0.001f) continue;
                JSONObject obj = new JSONObject();
                if (il.hasPos) {
                    obj.put("x", (double) il.cxFrac);
                    obj.put("y", (double) il.cyFrac);
                }
                if (Math.abs(il.scale - 1.0f) >= 0.001f) {
                    obj.put("s", (double) il.scale);
                }
                root.put(id, obj);
            }
        } catch (Exception ignored) { }
        return root.length() == 0 ? "" : root.toString();
    }

    public void resetLayout() {
        for (ItemLayout il : mItemLayouts.values()) {
            il.hasPos = false;
            il.cxFrac = 0f;
            il.cyFrac = 0f;
            il.scale = 1.0f;
        }
        if (getWidth() > 0 && getHeight() > 0) updateLayout(getWidth(), getHeight());
        invalidate();
    }

    public float getItemCenterX(String id) {
        ItemLayout il = mItemLayouts.get(id);
        return il != null ? il.cx : 0f;
    }

    public float getItemCenterY(String id) {
        ItemLayout il = mItemLayouts.get(id);
        return il != null ? il.cy : 0f;
    }

    public float getItemScale(String id) {
        ItemLayout il = mItemLayouts.get(id);
        return il != null ? il.scale : 1.0f;
    }

    public void setItemPosition(String id, float cxPx, float cyPx) {
        ItemLayout il = mItemLayouts.get(id);
        int w = getWidth(), h = getHeight();
        if (il == null || w <= 0 || h <= 0) return;
        float cx = clampCenter(cxPx, il.halfW, w);
        float cy = clampCenter(cyPx, il.halfH, h);
        il.hasPos = true;
        il.cxFrac = cx / (float) w;
        il.cyFrac = cy / (float) h;
        updateLayout(w, h);
        invalidate();
    }

    public void setItemScale(String id, float scale) {
        ItemLayout il = mItemLayouts.get(id);
        if (il == null) return;
        il.scale = clampItemScale(scale);
        if (getWidth() > 0 && getHeight() > 0) updateLayout(getWidth(), getHeight());
        invalidate();
    }

    public RectF getItemBounds(String id) {
        ItemLayout il = mItemLayouts.get(id);
        if (il == null) return new RectF();
        return new RectF(il.cx - il.halfW, il.cy - il.halfH, il.cx + il.halfW, il.cy + il.halfH);
    }

    public String hitTestItem(float x, float y) {
        String bestId = null;
        float bestDistSq = Float.MAX_VALUE;
        for (String id : ITEM_IDS) {
            ItemLayout il = mItemLayouts.get(id);
            if (il == null) continue;
            if (itemContains(id, il, x, y)) {
                float dx = x - il.cx;
                float dy = y - il.cy;
                float distSq = dx * dx + dy * dy;
                if (distSq < bestDistSq) {
                    bestDistSq = distSq;
                    bestId = id;
                }
            }
        }
        return bestId;
    }

    private boolean itemContains(String id, ItemLayout il, float x, float y) {
        switch (id) {
            case ITEM_DPAD:
                if (mBtnUp.contains(x, y) || mBtnDown.contains(x, y)
                        || mBtnLeft.contains(x, y) || mBtnRight.contains(x, y)) return true;
                break;
            case ITEM_FACE:
                if (mBtnTriangle.contains(x, y) || mBtnCross.contains(x, y)
                        || mBtnSquare.contains(x, y) || mBtnCircle.contains(x, y)) return true;
                break;
            case ITEM_MENU: {
                float hitR = Math.max(mBtnMenu.radius * 1.25f, 20.0f * mDp);
                float dx = x - il.cx, dy = y - il.cy;
                return dx * dx + dy * dy <= hitR * hitR;
            }
            case ITEM_ANALOG: {
                float hitR = Math.max(mAnalogRadius * 1.15f, 24.0f * mDp);
                float dx = x - il.cx, dy = y - il.cy;
                return dx * dx + dy * dy <= hitR * hitR;
            }
            default:
                break;
        }
        float padX = Math.max(il.halfW * 0.15f, 8.0f * mDp);
        float padY = Math.max(il.halfH * 0.15f, 8.0f * mDp);
        return x >= (il.cx - il.halfW - padX) && x <= (il.cx + il.halfW + padX)
                && y >= (il.cy - il.halfH - padY) && y <= (il.cy + il.halfH + padY);
    }

    private static float clampItemScale(float s) {
        return Math.max(MIN_ITEM_SCALE, Math.min(MAX_ITEM_SCALE, s));
    }

    private static float clampCenter(float c, float halfExtent, float dim) {
        float min = Math.min(halfExtent, dim * 0.5f);
        float max = Math.max(dim - halfExtent, dim * 0.5f);
        return Math.max(min, Math.min(max, c));
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        if (w <= 0 || h <= 0) return;
        updateLayout(w, h);
    }

    private void updateLayout(int w, int h) {
        float density = getResources().getDisplayMetrics().density;
        if (density <= 0) density = 1.0f;
        float minDimDp = Math.min(w, h) / density;
        float scale = Math.max(0.75f, Math.min(1.25f, minDimDp / 360.0f));
        float dp = density * scale * mUserScale;
        mDp = dp;

        // Stroke widths
        mNormalStrokePaint.setStrokeWidth(1.8f * dp);
        mPressedStrokePaint.setStrokeWidth(2.2f * dp);
        mRestBaseStrokePaint.setStrokeWidth(1.6f * dp);
        mRestPinStrokePaint.setStrokeWidth(1.8f * dp);

        float marginX = Math.max(18.0f * dp, w * 0.025f);
        float marginXRight = Math.max(18.0f * dp, w * 0.025f);
        float marginTop = Math.max(10.0f * dp, h * 0.025f);
        float marginBottom = Math.max(12.0f * dp, h * 0.025f);

        // L and R buttons (~90x44dp)
        float defLrW = 90.0f * dp;
        float defLrH = 44.0f * dp;

        ItemLayout ilL = mItemLayouts.get(ITEM_L);
        float sL = ilL.scale;
        float lW = defLrW * sL;
        float lH = defLrH * sL;
        float lCorner = 8.0f * dp * sL;
        float lCx = ilL.hasPos ? clampCenter(ilL.cxFrac * w, lW * 0.5f, w) : (marginX + defLrW * 0.5f);
        float lCy = ilL.hasPos ? clampCenter(ilL.cyFrac * h, lH * 0.5f, h) : (marginTop + defLrH * 0.5f);
        if (!ilL.hasPos && sL != 1.0f) {
            lCx = clampCenter(lCx, lW * 0.5f, w);
            lCy = clampCenter(lCy, lH * 0.5f, h);
        }
        ilL.cx = lCx; ilL.cy = lCy; ilL.halfW = lW * 0.5f; ilL.halfH = lH * 0.5f;
        mBtnL.itemScale = sL;
        mBtnL.update(lCx - lW * 0.5f, lCy - lH * 0.5f, lCx + lW * 0.5f, lCy + lH * 0.5f, lCorner);

        ItemLayout ilR = mItemLayouts.get(ITEM_R);
        float sR = ilR.scale;
        float rW = defLrW * sR;
        float rH = defLrH * sR;
        float rCorner = 8.0f * dp * sR;
        float rCx = ilR.hasPos ? clampCenter(ilR.cxFrac * w, rW * 0.5f, w) : (w - marginXRight - defLrW * 0.5f);
        float rCy = ilR.hasPos ? clampCenter(ilR.cyFrac * h, rH * 0.5f, h) : (marginTop + defLrH * 0.5f);
        if (!ilR.hasPos && sR != 1.0f) {
            rCx = clampCenter(rCx, rW * 0.5f, w);
            rCy = clampCenter(rCy, rH * 0.5f, h);
        }
        ilR.cx = rCx; ilR.cy = rCy; ilR.halfW = rW * 0.5f; ilR.halfH = rH * 0.5f;
        mBtnR.itemScale = sR;
        mBtnR.update(rCx - rW * 0.5f, rCy - rH * 0.5f, rCx + rW * 0.5f, rCy + rH * 0.5f, rCorner);

        // Menu button (~40dp, top center)
        ItemLayout ilMenu = mItemLayouts.get(ITEM_MENU);
        float sMenu = ilMenu.scale;
        float defMenuRadius = 20.0f * dp;
        float menuRadius = defMenuRadius * sMenu;
        float menuCx = ilMenu.hasPos ? clampCenter(ilMenu.cxFrac * w, menuRadius, w) : (w / 2.0f);
        float menuCy = ilMenu.hasPos ? clampCenter(ilMenu.cyFrac * h, menuRadius, h) : (marginTop + defMenuRadius);
        if (!ilMenu.hasPos && sMenu != 1.0f) {
            menuCx = clampCenter(menuCx, menuRadius, w);
            menuCy = clampCenter(menuCy, menuRadius, h);
        }
        ilMenu.cx = menuCx; ilMenu.cy = menuCy; ilMenu.halfW = menuRadius; ilMenu.halfH = menuRadius;
        mBtnMenu.itemScale = sMenu;
        mBtnMenu.update(menuCx, menuCy, menuRadius);

        // Select and Start (~64x30dp, bottom center, side by side)
        float defSsW = 64.0f * dp;
        float defSsH = 30.0f * dp;
        float defSsBottom = h - marginBottom;
        float defSsTop = defSsBottom - defSsH;

        ItemLayout ilSel = mItemLayouts.get(ITEM_SELECT);
        float sSel = ilSel.scale;
        float selW = defSsW * sSel;
        float selH = defSsH * sSel;
        float selCorner = 6.0f * dp * sSel;
        float selCx = ilSel.hasPos ? clampCenter(ilSel.cxFrac * w, selW * 0.5f, w)
                : (w / 2.0f - 8.0f * dp - defSsW * 0.5f);
        float selCy = ilSel.hasPos ? clampCenter(ilSel.cyFrac * h, selH * 0.5f, h)
                : ((defSsTop + defSsBottom) * 0.5f);
        if (!ilSel.hasPos && sSel != 1.0f) {
            selCx = clampCenter(selCx, selW * 0.5f, w);
            selCy = clampCenter(selCy, selH * 0.5f, h);
        }
        ilSel.cx = selCx; ilSel.cy = selCy; ilSel.halfW = selW * 0.5f; ilSel.halfH = selH * 0.5f;
        mBtnSelect.itemScale = sSel;
        mBtnSelect.update(selCx - selW * 0.5f, selCy - selH * 0.5f, selCx + selW * 0.5f, selCy + selH * 0.5f, selCorner);

        ItemLayout ilStart = mItemLayouts.get(ITEM_START);
        float sStart = ilStart.scale;
        float startW = defSsW * sStart;
        float startH = defSsH * sStart;
        float startCorner = 6.0f * dp * sStart;
        float startCx = ilStart.hasPos ? clampCenter(ilStart.cxFrac * w, startW * 0.5f, w)
                : (w / 2.0f + 8.0f * dp + defSsW * 0.5f);
        float startCy = ilStart.hasPos ? clampCenter(ilStart.cyFrac * h, startH * 0.5f, h)
                : ((defSsTop + defSsBottom) * 0.5f);
        if (!ilStart.hasPos && sStart != 1.0f) {
            startCx = clampCenter(startCx, startW * 0.5f, w);
            startCy = clampCenter(startCy, startH * 0.5f, h);
        }
        ilStart.cx = startCx; ilStart.cy = startCy; ilStart.halfW = startW * 0.5f; ilStart.halfH = startH * 0.5f;
        mBtnStart.itemScale = sStart;
        mBtnStart.update(startCx - startW * 0.5f, startCy - startH * 0.5f, startCx + startW * 0.5f, startCy + startH * 0.5f, startCorner);

        // D-Pad (~44dp buttons, cross, above analog on left)
        float defDpadBtnRadius = 22.0f * dp;
        float defDpadOffset = 38.0f * dp;
        float defDpadCenterX = marginX + 60.0f * dp;
        float defDpadCenterY = marginTop + defLrH + 65.0f * dp;

        ItemLayout ilDpad = mItemLayouts.get(ITEM_DPAD);
        float sDpad = ilDpad.scale;
        float dpadBtnRadius = defDpadBtnRadius * sDpad;
        float dpadOffset = defDpadOffset * sDpad;
        float dpadHalf = dpadOffset + dpadBtnRadius;
        float dpadCenterX = ilDpad.hasPos ? clampCenter(ilDpad.cxFrac * w, dpadHalf, w) : defDpadCenterX;
        float dpadCenterY = ilDpad.hasPos ? clampCenter(ilDpad.cyFrac * h, dpadHalf, h) : defDpadCenterY;
        if (!ilDpad.hasPos && sDpad != 1.0f) {
            dpadCenterX = clampCenter(dpadCenterX, dpadHalf, w);
            dpadCenterY = clampCenter(dpadCenterY, dpadHalf, h);
        }
        ilDpad.cx = dpadCenterX; ilDpad.cy = dpadCenterY; ilDpad.halfW = dpadHalf; ilDpad.halfH = dpadHalf;
        mDpadCenterX = dpadCenterX;
        mDpadCenterY = dpadCenterY;
        mDpadGroupRadius = dpadOffset + dpadBtnRadius * 1.15f;
        mDpadDeadRadius = dpadBtnRadius * 0.35f;

        mBtnUp.itemScale = sDpad;
        mBtnDown.itemScale = sDpad;
        mBtnLeft.itemScale = sDpad;
        mBtnRight.itemScale = sDpad;
        mBtnUp.update(dpadCenterX, dpadCenterY - dpadOffset, dpadBtnRadius);
        mBtnDown.update(dpadCenterX, dpadCenterY + dpadOffset, dpadBtnRadius);
        mBtnLeft.update(dpadCenterX - dpadOffset, dpadCenterY, dpadBtnRadius);
        mBtnRight.update(dpadCenterX + dpadOffset, dpadCenterY, dpadBtnRadius);

        // Face buttons (~56dp each, diamond on bottom right)
        float defFaceRadius = 27.0f * dp;
        float defFaceOffset = 46.0f * dp;
        float defFaceCenterX = w - marginXRight - 75.0f * dp;
        float defFaceCenterY = h - marginBottom - 75.0f * dp;

        ItemLayout ilFace = mItemLayouts.get(ITEM_FACE);
        float sFace = ilFace.scale;
        float faceRadius = defFaceRadius * sFace;
        float faceOffset = defFaceOffset * sFace;
        float faceHalf = faceOffset + faceRadius;
        float faceCenterX = ilFace.hasPos ? clampCenter(ilFace.cxFrac * w, faceHalf, w) : defFaceCenterX;
        float faceCenterY = ilFace.hasPos ? clampCenter(ilFace.cyFrac * h, faceHalf, h) : defFaceCenterY;
        if (!ilFace.hasPos && sFace != 1.0f) {
            faceCenterX = clampCenter(faceCenterX, faceHalf, w);
            faceCenterY = clampCenter(faceCenterY, faceHalf, h);
        }
        ilFace.cx = faceCenterX; ilFace.cy = faceCenterY; ilFace.halfW = faceHalf; ilFace.halfH = faceHalf;

        mBtnTriangle.itemScale = sFace;
        mBtnCross.itemScale = sFace;
        mBtnSquare.itemScale = sFace;
        mBtnCircle.itemScale = sFace;
        mBtnTriangle.update(faceCenterX, faceCenterY - faceOffset, faceRadius);
        mBtnCross.update(faceCenterX, faceCenterY + faceOffset, faceRadius);
        mBtnSquare.update(faceCenterX - faceOffset, faceCenterY, faceRadius);
        mBtnCircle.update(faceCenterX + faceOffset, faceCenterY, faceRadius);

        // Analog stick (~60dp radius)
        float defAnalogRadius = 60.0f * dp;
        float defDpadBottom = defDpadCenterY + defDpadOffset + defDpadBtnRadius;
        float defAnalogX = defDpadCenterX;
        float defAnalogY = Math.max(defDpadBottom + defAnalogRadius + 15.0f * dp,
                h - marginBottom - defAnalogRadius - 10.0f * dp);

        ItemLayout ilAnalog = mItemLayouts.get(ITEM_ANALOG);
        float sAnalog = ilAnalog.scale;
        mAnalogScale = sAnalog;
        mAnalogRadius = defAnalogRadius * sAnalog;
        mAnalogPinRadius = 26.0f * dp * sAnalog;
        mDefaultAnalogX = ilAnalog.hasPos ? clampCenter(ilAnalog.cxFrac * w, mAnalogRadius, w) : defAnalogX;
        mDefaultAnalogY = ilAnalog.hasPos ? clampCenter(ilAnalog.cyFrac * h, mAnalogRadius, h) : defAnalogY;
        if (!ilAnalog.hasPos && sAnalog != 1.0f) {
            mDefaultAnalogX = clampCenter(mDefaultAnalogX, mAnalogRadius, w);
            mDefaultAnalogY = clampCenter(mDefaultAnalogY, mAnalogRadius, h);
        }
        ilAnalog.cx = mDefaultAnalogX;
        ilAnalog.cy = mDefaultAnalogY;
        ilAnalog.halfW = mAnalogRadius;
        ilAnalog.halfH = mAnalogRadius;

        // Analog zone: default bottom-left area when analog is unmodified; follows center & scale when customized
        if (!ilAnalog.hasPos && Math.abs(sAnalog - 1.0f) < 0.001f) {
            mAnalogZoneLeft = 0f;
            mAnalogZoneRight = w * 0.45f;
            float dpadBottomRef = (!ilDpad.hasPos && Math.abs(sDpad - 1.0f) < 0.001f)
                    ? (dpadCenterY + dpadOffset + dpadBtnRadius)
                    : defDpadBottom;
            mAnalogZoneTop = Math.max(h * 0.40f, dpadBottomRef + 5.0f * dp);
            mAnalogZoneBottom = h;
        } else {
            float zoneR = mAnalogRadius * 1.85f;
            mAnalogZoneLeft = mDefaultAnalogX - zoneR;
            mAnalogZoneRight = mDefaultAnalogX + zoneR;
            mAnalogZoneTop = mDefaultAnalogY - zoneR;
            mAnalogZoneBottom = mDefaultAnalogY + zoneR;
        }
    }

    private boolean isInAnalogZone(float x, float y) {
        return x >= mAnalogZoneLeft && x <= mAnalogZoneRight && y >= mAnalogZoneTop && y <= mAnalogZoneBottom;
    }

    private int getPointerButton(int pointerId) {
        if (pointerId >= 0 && pointerId < mPointerButton.length) {
            return mPointerButton[pointerId];
        }
        return 0;
    }

    private void setPointerButton(int pointerId, int button) {
        if (pointerId >= 0 && pointerId < mPointerButton.length) {
            mPointerButton[pointerId] = button;
        }
    }

    private static final int[] DPAD_SECTORS = {
            BTN_RIGHT,
            BTN_DOWN | BTN_RIGHT,
            BTN_DOWN,
            BTN_DOWN | BTN_LEFT,
            BTN_LEFT,
            BTN_UP | BTN_LEFT,
            BTN_UP,
            BTN_UP | BTN_RIGHT
    };

    private int getButtonAt(float x, float y) {
        // D-pad keeps its original PSP role (camera/menus); detect 8 directions inside the group circle
        // with a small dead center so sliding between cardinals and diagonals feels continuous.
        if (mDpadGroupRadius > 0f) {
            float dx = x - mDpadCenterX;
            float dy = y - mDpadCenterY;
            float distSq = dx * dx + dy * dy;
            if (distSq <= mDpadGroupRadius * mDpadGroupRadius) {
                if (distSq < mDpadDeadRadius * mDpadDeadRadius) return 0;
                double deg = Math.toDegrees(Math.atan2(dy, dx));
                int sector = (int) Math.floor(((deg + 360.0 + 22.5) % 360.0) / 45.0) & 7;
                return DPAD_SECTORS[sector];
            }
        }

        int bestMask = 0;
        float bestDistSq = Float.MAX_VALUE;
        for (int i = 0; i < mButtons.size(); i++) {
            Button b = mButtons.get(i);
            if (b.contains(x, y)) {
                float distSq = b.distSqToCenter(x, y);
                if (distSq < bestDistSq) {
                    bestDistSq = distSq;
                    bestMask = b.mask;
                }
            }
        }
        return bestMask;
    }

    private void onCamPointerUp(float x, float y, long upTime) {
        float dp = mDp > 0f ? mDp : 1.0f;
        float moveDp = (float) Math.hypot(x - mCamDownX, y - mCamDownY) / dp;
        if (moveDp > mCamMaxMoveDp) mCamMaxMoveDp = moveDp;
        long durMs = upTime - mCamDownTime;
        // Quick double-tap in the camera zone triggers R3 camera reset behind Aya.
        if (mCamMaxMoveDp < 12.0f && durMs >= 0L && durMs < 250L) {
            long sincePrevMs = upTime - mLastCamTapTime;
            float distPrevDp = (float) Math.hypot(x - mLastCamTapX, y - mLastCamTapY) / dp;
            if (mLastCamTapTime >= 0L && sincePrevMs >= 0L && sincePrevMs < 350L && distPrevDp < 60.0f) {
                if (!mEditMode) nativeTouchCam(0f, 0f, 1);
                mLastCamTapTime = -1L;
            } else {
                mLastCamTapTime = upTime;
                mLastCamTapX = x;
                mLastCamTapY = y;
            }
        } else {
            mLastCamTapTime = -1L;
        }
        mCamPointerId = -1;
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (mEditMode) return false;
        int action = event.getActionMasked();
        int actionIndex = event.getActionIndex();
        int pointerId = event.getPointerId(actionIndex);
        float dp = mDp > 0f ? mDp : 1.0f;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float x = event.getX(actionIndex);
                float y = event.getY(actionIndex);
                int btn = getButtonAt(x, y);
                if (btn != 0) {
                    setPointerButton(pointerId, btn);
                    performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                } else if (mAnalogPointerId == -1 && isInAnalogZone(x, y)) {
                    mAnalogPointerId = pointerId;
                    mAnalogActive = true;
                    mAnalogCenterX = x;
                    mAnalogCenterY = y;
                    mAnalogCurrentX = x;
                    mAnalogCurrentY = y;
                } else if (mCamPointerId == -1 && x >= getWidth() * 0.40f) {
                    // Right-side swipe drives camera look just like PC mouse look.
                    mCamPointerId = pointerId;
                    mCamLastX = x;
                    mCamLastY = y;
                    mCamDownX = x;
                    mCamDownY = y;
                    mCamDownTime = event.getEventTime();
                    mCamMaxMoveDp = 0f;
                }
                break;
            }

            case MotionEvent.ACTION_MOVE: {
                int count = event.getPointerCount();
                for (int i = 0; i < count; i++) {
                    int pid = event.getPointerId(i);
                    float px = event.getX(i);
                    float py = event.getY(i);
                    if (pid == mAnalogPointerId) {
                        mAnalogCurrentX = px;
                        mAnalogCurrentY = py;
                    } else if (pid == mCamPointerId) {
                        float dxDp = (px - mCamLastX) / dp;
                        float dyDp = (py - mCamLastY) / dp;
                        mCamLastX = px;
                        mCamLastY = py;
                        float moveDp = (float) Math.hypot(px - mCamDownX, py - mCamDownY) / dp;
                        if (moveDp > mCamMaxMoveDp) mCamMaxMoveDp = moveDp;
                        if (!mEditMode && (dxDp != 0f || dyDp != 0f)) {
                            nativeTouchCam(dxDp, dyDp, 0);
                        }
                    } else {
                        int oldBtn = getPointerButton(pid);
                        int newBtn = getButtonAt(px, py);
                        if (newBtn != oldBtn) {
                            if (newBtn != 0) {
                                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                            }
                            setPointerButton(pid, newBtn);
                        }
                    }
                }
                break;
            }

            case MotionEvent.ACTION_POINTER_UP: {
                if (pointerId == mAnalogPointerId) {
                    mAnalogPointerId = -1;
                    mAnalogActive = false;
                } else if (pointerId == mCamPointerId) {
                    onCamPointerUp(event.getX(actionIndex), event.getY(actionIndex), event.getEventTime());
                } else {
                    setPointerButton(pointerId, 0);
                }
                break;
            }

            case MotionEvent.ACTION_UP: {
                if (pointerId == mCamPointerId) {
                    onCamPointerUp(event.getX(actionIndex), event.getY(actionIndex), event.getEventTime());
                }
                resetTouches();
                return true;
            }

            case MotionEvent.ACTION_CANCEL: {
                mLastCamTapTime = -1L;
                resetTouches();
                return true;
            }
        }

        updateState();
        return true;
    }

    private void updateState() {
        int buttons = 0;
        for (int i = 0; i < mPointerButton.length; i++) {
            buttons |= mPointerButton[i];
        }

        int lx = -1;
        int ly = -1;
        if (mAnalogActive) {
            float dx = mAnalogCurrentX - mAnalogCenterX;
            float dy = mAnalogCurrentY - mAnalogCenterY;
            float dist = (float) Math.hypot(dx, dy);
            // Small radial deadzone keeps tiny thumb jitter from moving Aya while staying active.
            if (mAnalogRadius <= 0f || dist < mAnalogRadius * 0.12f) {
                lx = 128;
                ly = 128;
            } else {
                if (dist > mAnalogRadius) {
                    dx = (dx / dist) * mAnalogRadius;
                    dy = (dy / dist) * mAnalogRadius;
                }
                float normX = dx / mAnalogRadius;
                float normY = dy / mAnalogRadius;
                lx = Math.max(0, Math.min(255, Math.round(128.0f + normX * (normX >= 0 ? 127.0f : 128.0f))));
                ly = Math.max(0, Math.min(255, Math.round(128.0f + normY * (normY >= 0 ? 127.0f : 128.0f))));
            }
        }

        boolean stateChanged = (buttons != mLastButtons || lx != mLastLx || ly != mLastLy);
        if (stateChanged) {
            mLastButtons = buttons;
            mLastLx = lx;
            mLastLy = ly;
            if (!mEditMode) nativeTouch(buttons, lx, ly);
            invalidate();
        } else if (mAnalogActive) {
            invalidate();
        }
    }

    public void resetTouches() {
        mAnalogPointerId = -1;
        mAnalogActive = false;
        mCamPointerId = -1;
        for (int i = 0; i < mPointerButton.length; i++) {
            mPointerButton[i] = 0;
        }
        if (mLastButtons != 0 || mLastLx != -1 || mLastLy != -1) {
            mLastButtons = 0;
            mLastLx = -1;
            mLastLy = -1;
            if (!mEditMode) nativeTouch(0, -1, -1);
            invalidate();
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasWindowFocus) {
        super.onWindowFocusChanged(hasWindowFocus);
        if (!hasWindowFocus) {
            resetTouches();
        }
    }

    @Override
    protected void onDetachedFromWindow() {
        super.onDetachedFromWindow();
        resetTouches();
    }

    @Override
    public void setVisibility(int visibility) {
        super.setVisibility(visibility);
        if (visibility != VISIBLE) {
            resetTouches();
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);

        // Draw buttons
        for (int i = 0; i < mButtons.size(); i++) {
            Button b = mButtons.get(i);
            boolean pressed = (mLastButtons & b.mask) != 0;
            b.draw(canvas, pressed, this);
        }

        // Draw analog stick
        if (!mAnalogActive) {
            // Rest position
            canvas.drawCircle(mDefaultAnalogX, mDefaultAnalogY, mAnalogRadius, mRestBaseFillPaint);
            canvas.drawCircle(mDefaultAnalogX, mDefaultAnalogY, mAnalogRadius, mRestBaseStrokePaint);

            canvas.drawCircle(mDefaultAnalogX, mDefaultAnalogY, mAnalogPinRadius, mRestPinFillPaint);
            canvas.drawCircle(mDefaultAnalogX, mDefaultAnalogY, mAnalogPinRadius, mRestPinStrokePaint);
            canvas.drawCircle(mDefaultAnalogX, mDefaultAnalogY, 2.5f * mDp * mAnalogScale, mRestPinStrokePaint);
        } else {
            // Floating active position
            canvas.drawCircle(mAnalogCenterX, mAnalogCenterY, mAnalogRadius, mNormalFillPaint);
            canvas.drawCircle(mAnalogCenterX, mAnalogCenterY, mAnalogRadius, mNormalStrokePaint);

            float dx = mAnalogCurrentX - mAnalogCenterX;
            float dy = mAnalogCurrentY - mAnalogCenterY;
            float dist = (float) Math.hypot(dx, dy);
            if (dist > mAnalogRadius) {
                dx = (dx / dist) * mAnalogRadius;
                dy = (dy / dist) * mAnalogRadius;
            }
            float pinX = mAnalogCenterX + dx;
            float pinY = mAnalogCenterY + dy;

            canvas.drawCircle(pinX, pinY, mAnalogPinRadius, mPressedFillPaint);
            canvas.drawCircle(pinX, pinY, mAnalogPinRadius, mPressedStrokePaint);
            canvas.drawCircle(pinX, pinY, 3.0f * mDp * mAnalogScale, mPressedStrokePaint);
        }
    }

    // Button hierarchy
    private abstract static class Button {
        final int mask;
        float itemScale = 1.0f;
        Button(int mask) { this.mask = mask; }
        abstract boolean contains(float x, float y);
        abstract float distSqToCenter(float x, float y);
        abstract void draw(Canvas canvas, boolean pressed, TouchControls tc);
    }

    private static class CircleButton extends Button {
        float cx, cy, radius;
        final int symbolType;
        final Path path = new Path();

        CircleButton(int mask, int symbolType) {
            super(mask);
            this.symbolType = symbolType;
        }

        void update(float cx, float cy, float radius) {
            this.cx = cx;
            this.cy = cy;
            this.radius = radius;
            path.reset();
            if (symbolType == 1) { // UP
                path.moveTo(cx, cy - radius * 0.45f);
                path.lineTo(cx - radius * 0.35f, cy + radius * 0.25f);
                path.lineTo(cx + radius * 0.35f, cy + radius * 0.25f);
                path.close();
            } else if (symbolType == 2) { // DOWN
                path.moveTo(cx, cy + radius * 0.45f);
                path.lineTo(cx - radius * 0.35f, cy - radius * 0.25f);
                path.lineTo(cx + radius * 0.35f, cy - radius * 0.25f);
                path.close();
            } else if (symbolType == 3) { // LEFT
                path.moveTo(cx - radius * 0.45f, cy);
                path.lineTo(cx + radius * 0.25f, cy - radius * 0.35f);
                path.lineTo(cx + radius * 0.25f, cy + radius * 0.35f);
                path.close();
            } else if (symbolType == 4) { // RIGHT
                path.moveTo(cx + radius * 0.45f, cy);
                path.lineTo(cx - radius * 0.25f, cy - radius * 0.35f);
                path.lineTo(cx - radius * 0.25f, cy + radius * 0.35f);
                path.close();
            } else if (symbolType == 5) { // TRIANGLE
                path.moveTo(cx, cy - radius * 0.45f);
                path.lineTo(cx - radius * 0.42f, cy + radius * 0.32f);
                path.lineTo(cx + radius * 0.42f, cy + radius * 0.32f);
                path.close();
            }
        }

        @Override
        boolean contains(float x, float y) {
            float hitRadius = radius * 1.20f;
            float dx = x - cx;
            float dy = y - cy;
            return (dx * dx + dy * dy) <= (hitRadius * hitRadius);
        }

        @Override
        float distSqToCenter(float x, float y) {
            float dx = x - cx;
            float dy = y - cy;
            return dx * dx + dy * dy;
        }

        @Override
        void draw(Canvas canvas, boolean pressed, TouchControls tc) {
            Paint fill = pressed ? tc.mPressedFillPaint : tc.mNormalFillPaint;
            Paint stroke = pressed ? tc.mPressedStrokePaint : tc.mNormalStrokePaint;

            canvas.drawCircle(cx, cy, radius, fill);
            canvas.drawCircle(cx, cy, radius, stroke);

            float dp = tc.mDp * itemScale;
            if (symbolType >= 1 && symbolType <= 4) {
                tc.mArrowPaint.setColor(pressed ? Color.argb(230, 255, 255, 255) : Color.argb(140, 255, 255, 255));
                canvas.drawPath(path, tc.mArrowPaint);
            } else if (symbolType == 5) {
                // Triangle (Green)
                tc.mSymbolPaint.setColor(pressed ? Color.argb(240, 76, 175, 80) : Color.argb(160, 76, 175, 80));
                tc.mSymbolPaint.setStrokeWidth(2.8f * dp);
                canvas.drawPath(path, tc.mSymbolPaint);
            } else if (symbolType == 6) {
                // Circle (Red)
                tc.mSymbolPaint.setColor(pressed ? Color.argb(240, 229, 57, 53) : Color.argb(160, 229, 57, 53));
                tc.mSymbolPaint.setStrokeWidth(2.8f * dp);
                canvas.drawCircle(cx, cy, radius * 0.38f, tc.mSymbolPaint);
            } else if (symbolType == 7) {
                // Cross (Blue)
                tc.mSymbolPaint.setColor(pressed ? Color.argb(240, 33, 150, 243) : Color.argb(160, 33, 150, 243));
                tc.mSymbolPaint.setStrokeWidth(2.8f * dp);
                float arm = radius * 0.35f;
                canvas.drawLine(cx - arm, cy - arm, cx + arm, cy + arm, tc.mSymbolPaint);
                canvas.drawLine(cx - arm, cy + arm, cx + arm, cy - arm, tc.mSymbolPaint);
            } else if (symbolType == 8) {
                // Square (Pink)
                tc.mSymbolPaint.setColor(pressed ? Color.argb(240, 233, 30, 99) : Color.argb(160, 233, 30, 99));
                tc.mSymbolPaint.setStrokeWidth(2.8f * dp);
                float s = radius * 0.35f;
                canvas.drawRect(cx - s, cy - s, cx + s, cy + s, tc.mSymbolPaint);
            } else if (symbolType == 9) {
                // Menu (3 horizontal lines)
                tc.mMenuLinePaint.setColor(pressed ? Color.argb(240, 255, 255, 255) : Color.argb(160, 255, 255, 255));
                tc.mMenuLinePaint.setStrokeWidth(2.4f * dp);
                float halfLen = radius * 0.45f;
                float spacing = radius * 0.28f;
                canvas.drawLine(cx - halfLen, cy - spacing, cx + halfLen, cy - spacing, tc.mMenuLinePaint);
                canvas.drawLine(cx - halfLen, cy, cx + halfLen, cy, tc.mMenuLinePaint);
                canvas.drawLine(cx - halfLen, cy + spacing, cx + halfLen, cy + spacing, tc.mMenuLinePaint);
            }
        }
    }

    private static class RectButton extends Button {
        final RectF rect = new RectF();
        float cornerRadius;
        String text;
        float textSizeDp;

        RectButton(int mask, String text, float textSizeDp) {
            super(mask);
            this.text = text;
            this.textSizeDp = textSizeDp;
        }

        void update(float left, float top, float right, float bottom, float cornerRadius) {
            this.rect.set(left, top, right, bottom);
            this.cornerRadius = cornerRadius;
        }

        @Override
        boolean contains(float x, float y) {
            float padX = rect.width() * 0.10f;
            float padY = rect.height() * 0.10f;
            return x >= (rect.left - padX) && x <= (rect.right + padX)
                    && y >= (rect.top - padY) && y <= (rect.bottom + padY);
        }

        @Override
        float distSqToCenter(float x, float y) {
            float dx = x - rect.centerX();
            float dy = y - rect.centerY();
            return dx * dx + dy * dy;
        }

        @Override
        void draw(Canvas canvas, boolean pressed, TouchControls tc) {
            Paint fill = pressed ? tc.mPressedFillPaint : tc.mNormalFillPaint;
            Paint stroke = pressed ? tc.mPressedStrokePaint : tc.mNormalStrokePaint;

            canvas.drawRoundRect(rect, cornerRadius, cornerRadius, fill);
            canvas.drawRoundRect(rect, cornerRadius, cornerRadius, stroke);

            float dp = tc.mDp * itemScale;
            tc.mTextPaint.setTextSize(textSizeDp * dp);
            tc.mTextPaint.setColor(pressed ? Color.argb(240, 255, 255, 255) : Color.argb(160, 255, 255, 255));

            Paint.FontMetrics fm = tc.mTextPaint.getFontMetrics();
            float textY = rect.centerY() - (fm.ascent + fm.descent) / 2.0f;
            canvas.drawText(text, rect.centerX(), textY, tc.mTextPaint);
        }
    }
}
