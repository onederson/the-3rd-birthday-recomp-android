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

import java.util.ArrayList;
import java.util.List;

/**
 * Transparent, fullscreen touch overlay providing virtual PSP controls.
 * Dispatches input changes to libmain.so via nativeTouch().
 */
public class TouchControls extends View {

    public static native void nativeTouch(int buttons, int lx, int ly);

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
        float lrWidth = 90.0f * dp;
        float lrHeight = 44.0f * dp;
        float lrCorner = 8.0f * dp;
        mBtnL.update(marginX, marginTop, marginX + lrWidth, marginTop + lrHeight, lrCorner);
        mBtnR.update(w - marginXRight - lrWidth, marginTop, w - marginXRight, marginTop + lrHeight, lrCorner);

        // Menu button (~40dp, top center)
        float menuRadius = 20.0f * dp;
        mBtnMenu.update(w / 2.0f, marginTop + menuRadius, menuRadius);

        // Select and Start (~64x30dp, bottom center, side by side)
        float ssWidth = 64.0f * dp;
        float ssHeight = 30.0f * dp;
        float ssCorner = 6.0f * dp;
        float ssBottom = h - marginBottom;
        float ssTop = ssBottom - ssHeight;
        mBtnSelect.update(w / 2.0f - 8.0f * dp - ssWidth, ssTop, w / 2.0f - 8.0f * dp, ssBottom, ssCorner);
        mBtnStart.update(w / 2.0f + 8.0f * dp, ssTop, w / 2.0f + 8.0f * dp + ssWidth, ssBottom, ssCorner);

        // D-Pad (~44dp buttons, cross, above analog on left)
        float dpadBtnRadius = 22.0f * dp;
        float dpadOffset = 38.0f * dp;
        float dpadCenterX = marginX + 60.0f * dp;
        float dpadCenterY = marginTop + lrHeight + 65.0f * dp;

        mBtnUp.update(dpadCenterX, dpadCenterY - dpadOffset, dpadBtnRadius);
        mBtnDown.update(dpadCenterX, dpadCenterY + dpadOffset, dpadBtnRadius);
        mBtnLeft.update(dpadCenterX - dpadOffset, dpadCenterY, dpadBtnRadius);
        mBtnRight.update(dpadCenterX + dpadOffset, dpadCenterY, dpadBtnRadius);

        // Face buttons (~56dp each, diamond on bottom right)
        float faceRadius = 27.0f * dp;
        float faceOffset = 46.0f * dp;
        float faceCenterX = w - marginXRight - 75.0f * dp;
        float faceCenterY = h - marginBottom - 75.0f * dp;

        mBtnTriangle.update(faceCenterX, faceCenterY - faceOffset, faceRadius);
        mBtnCross.update(faceCenterX, faceCenterY + faceOffset, faceRadius);
        mBtnSquare.update(faceCenterX - faceOffset, faceCenterY, faceRadius);
        mBtnCircle.update(faceCenterX + faceOffset, faceCenterY, faceRadius);

        // Analog stick (~60dp radius)
        mAnalogRadius = 60.0f * dp;
        mAnalogPinRadius = 26.0f * dp;
        mDefaultAnalogX = dpadCenterX;
        mDefaultAnalogY = Math.max(dpadCenterY + dpadOffset + dpadBtnRadius + mAnalogRadius + 15.0f * dp,
                h - marginBottom - mAnalogRadius - 10.0f * dp);

        // Analog zone: bottom-left area (~45% width, ~60% height, below D-pad)
        mAnalogZoneRight = w * 0.45f;
        float dpadBottom = dpadCenterY + dpadOffset + dpadBtnRadius;
        mAnalogZoneTop = Math.max(h * 0.40f, dpadBottom + 5.0f * dp);
        mAnalogZoneBottom = h;
    }

    private boolean isInAnalogZone(float x, float y) {
        return x >= 0 && x <= mAnalogZoneRight && y >= mAnalogZoneTop && y <= mAnalogZoneBottom;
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

    private int getButtonAt(float x, float y) {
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

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        int action = event.getActionMasked();
        int actionIndex = event.getActionIndex();
        int pointerId = event.getPointerId(actionIndex);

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
                } else {
                    setPointerButton(pointerId, 0);
                }
                break;
            }

            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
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
            if (dist > mAnalogRadius) {
                dx = (dx / dist) * mAnalogRadius;
                dy = (dy / dist) * mAnalogRadius;
            }
            float normX = dx / mAnalogRadius;
            float normY = dy / mAnalogRadius;
            lx = Math.max(0, Math.min(255, Math.round(128.0f + normX * (normX >= 0 ? 127.0f : 128.0f))));
            ly = Math.max(0, Math.min(255, Math.round(128.0f + normY * (normY >= 0 ? 127.0f : 128.0f))));
        }

        boolean stateChanged = (buttons != mLastButtons || lx != mLastLx || ly != mLastLy);
        if (stateChanged) {
            mLastButtons = buttons;
            mLastLx = lx;
            mLastLy = ly;
            nativeTouch(buttons, lx, ly);
            invalidate();
        } else if (mAnalogActive) {
            invalidate();
        }
    }

    public void resetTouches() {
        mAnalogPointerId = -1;
        mAnalogActive = false;
        for (int i = 0; i < mPointerButton.length; i++) {
            mPointerButton[i] = 0;
        }
        if (mLastButtons != 0 || mLastLx != -1 || mLastLy != -1) {
            mLastButtons = 0;
            mLastLx = -1;
            mLastLy = -1;
            nativeTouch(0, -1, -1);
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
            canvas.drawCircle(mDefaultAnalogX, mDefaultAnalogY, 2.5f * mDp, mRestPinStrokePaint);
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
            canvas.drawCircle(pinX, pinY, 3.0f * mDp, mPressedStrokePaint);
        }
    }

    // Button hierarchy
    private abstract static class Button {
        final int mask;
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

            float dp = tc.mDp;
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

            float dp = tc.mDp;
            tc.mTextPaint.setTextSize(textSizeDp * dp);
            tc.mTextPaint.setColor(pressed ? Color.argb(240, 255, 255, 255) : Color.argb(160, 255, 255, 255));

            Paint.FontMetrics fm = tc.mTextPaint.getFontMetrics();
            float textY = rect.centerY() - (fm.ascent + fm.descent) / 2.0f;
            canvas.drawText(text, rect.centerX(), textY, tc.mTextPaint);
        }
    }
}
