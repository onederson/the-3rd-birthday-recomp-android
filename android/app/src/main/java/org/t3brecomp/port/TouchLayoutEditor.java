package org.t3brecomp.port;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.DashPathEffect;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import java.util.Locale;

/**
 * Interactive overlay for dragging and resizing the on-screen touch controls.
 * Sits above TouchControls while TouchControls is in edit mode (no nativeTouch sent).
 */
public class TouchLayoutEditor extends FrameLayout {

    public interface Listener {
        void onDone(boolean saved, String json);
    }

    private static final int C_CARD = 0xEE15171B;
    private static final int C_LINE = 0xFF262A31;
    private static final int C_TEXT = 0xFFECEEF1;
    private static final int C_SUB = 0xFF8F96A0;
    private static final int C_ACCENT = 0xFFE8913A;
    private static final int C_ON_ACCENT = 0xFF1B1207;
    private static final int C_CTRL = 0xFF242830;

    private static final float SCALE_MIN = 0.50f;
    private static final float SCALE_MAX = 2.00f;
    private static final float SCALE_STEP = 0.05f;
    private static final int SCALE_STEPS = Math.round((SCALE_MAX - SCALE_MIN) / SCALE_STEP);

    private final TouchControls mControls;
    private final Listener mListener;
    private final float mDp;
    private final boolean mPt = "pt".equals(Locale.getDefault().getLanguage());

    private final OverlayView mOverlay;
    private final LinearLayout mTopBar;
    private final TextView mHintText;
    private final LinearLayout mScaleBox;
    private final TextView mScaleLabel;
    private final TextView mScaleValue;
    private final SeekBar mSeekBar;

    private String mInitialJson = "";
    private String mSelectedId = null;
    private boolean mUpdatingSeekBar = false;

    public TouchLayoutEditor(Context ctx, TouchControls controls, Listener listener) {
        super(ctx);
        mControls = controls;
        mListener = listener;
        mDp = getResources().getDisplayMetrics().density;
        setClickable(true);
        setFocusable(true);
        setFocusableInTouchMode(true);
        setDefaultFocusHighlightEnabled(false);

        mOverlay = new OverlayView(ctx);
        addView(mOverlay, new LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Top floating bar: hint when nothing selected, SeekBar when an item is selected
        mTopBar = new LinearLayout(ctx);
        mTopBar.setOrientation(LinearLayout.VERTICAL);
        mTopBar.setBackground(round(C_CARD, 12, C_LINE));
        mTopBar.setPadding(dp(14), dp(8), dp(14), dp(8));
        mTopBar.setClickable(true);

        mHintText = text(L("Toque num item para ajustar · Arraste para mover",
                "Tap an item to resize · Drag to move"), 13f, C_SUB, false);
        mHintText.setGravity(Gravity.CENTER);
        mTopBar.addView(mHintText);

        mScaleBox = new LinearLayout(ctx);
        mScaleBox.setOrientation(LinearLayout.VERTICAL);
        mScaleBox.setVisibility(GONE);

        LinearLayout header = new LinearLayout(ctx);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        mScaleLabel = text("", 13.5f, C_TEXT, true);
        mScaleValue = text("100%", 13.5f, C_ACCENT, true);
        LinearLayout.LayoutParams lpLabel = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lpLabel.rightMargin = dp(12);
        header.addView(mScaleLabel, lpLabel);
        header.addView(mScaleValue);
        mScaleBox.addView(header);

        mSeekBar = new SeekBar(ctx);
        mSeekBar.setMax(SCALE_STEPS);
        mSeekBar.setProgressTintList(ColorStateList.valueOf(C_ACCENT));
        mSeekBar.setThumbTintList(ColorStateList.valueOf(C_ACCENT));
        mSeekBar.setProgressBackgroundTintList(ColorStateList.valueOf(0xFF4A505A));
        mSeekBar.setPadding(dp(4), dp(6), dp(4), dp(2));
        mSeekBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar sb, int progress, boolean fromUser) {
                if (!fromUser || mUpdatingSeekBar || mSelectedId == null) return;
                float scale = SCALE_MIN + progress * SCALE_STEP;
                mControls.setItemScale(mSelectedId, scale);
                mScaleValue.setText(Math.round(scale * 100f) + "%");
                mOverlay.invalidate();
            }

            @Override public void onStartTrackingTouch(SeekBar sb) { }
            @Override public void onStopTrackingTouch(SeekBar sb) { }
        });
        LinearLayout.LayoutParams lpSb = new LinearLayout.LayoutParams(dp(280), dp(32));
        mScaleBox.addView(mSeekBar, lpSb);
        mTopBar.addView(mScaleBox);

        LayoutParams topLp = new LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        topLp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        topLp.topMargin = dp(58);
        addView(mTopBar, topLp);

        // Fixed footer with 3 actions: Reset to default, Cancel, Save
        LinearLayout footer = new LinearLayout(ctx);
        footer.setOrientation(LinearLayout.HORIZONTAL);
        footer.setGravity(Gravity.CENTER_VERTICAL);
        footer.setBackground(round(C_CARD, 12, C_LINE));
        footer.setPadding(dp(6), dp(6), dp(6), dp(6));
        footer.setClickable(true);

        TextView btnReset = footerButton(L("Voltar ao padrão", "Reset to default"), false);
        btnReset.setOnClickListener(v -> {
            mControls.resetLayout();
            syncScaleBar();
            mOverlay.invalidate();
        });

        TextView btnCancel = footerButton(L("Cancelar", "Cancel"), false);
        btnCancel.setOnClickListener(v -> cancel());

        TextView btnSave = footerButton(L("Salvar", "Save"), true);
        btnSave.setOnClickListener(v -> save());

        LinearLayout.LayoutParams btnLp1 = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        btnLp1.rightMargin = dp(6);
        LinearLayout.LayoutParams btnLp2 = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        btnLp2.rightMargin = dp(6);

        footer.addView(btnReset, btnLp1);
        footer.addView(btnCancel, btnLp2);
        footer.addView(btnSave);

        LayoutParams footLp = new LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        footLp.gravity = Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL;
        footLp.bottomMargin = dp(60);
        addView(footer, footLp);
    }

    public void open(String initialJson) {
        mInitialJson = initialJson != null ? initialJson : "";
        selectItem(null);
        setVisibility(VISIBLE);
        bringToFront();
        requestFocus();
        mOverlay.invalidate();
    }

    public void cancel() {
        mControls.loadLayoutJson(mInitialJson);
        selectItem(null);
        if (mListener != null) mListener.onDone(false, mInitialJson);
    }

    public void save() {
        String json = mControls.saveLayoutJson();
        selectItem(null);
        if (mListener != null) mListener.onDone(true, json);
    }

    private void selectItem(String id) {
        mSelectedId = id;
        syncScaleBar();
        mOverlay.invalidate();
    }

    private void syncScaleBar() {
        if (mSelectedId == null) {
            mHintText.setVisibility(VISIBLE);
            mScaleBox.setVisibility(GONE);
            return;
        }
        mHintText.setVisibility(GONE);
        mScaleBox.setVisibility(VISIBLE);
        float scale = mControls.getItemScale(mSelectedId);
        mScaleLabel.setText(L("Tamanho deste item", "Size of this item") + "  ·  " + itemName(mSelectedId));
        mScaleValue.setText(Math.round(scale * 100f) + "%");
        mUpdatingSeekBar = true;
        int prog = Math.max(0, Math.min(SCALE_STEPS, Math.round((scale - SCALE_MIN) / SCALE_STEP)));
        mSeekBar.setProgress(prog);
        mUpdatingSeekBar = false;
    }

    private String L(String pt, String en) {
        return mPt ? pt : en;
    }

    private int dp(float v) {
        return Math.round(v * mDp);
    }

    private String itemName(String id) {
        switch (id) {
            case TouchControls.ITEM_DPAD:   return L("Direcional", "D-Pad");
            case TouchControls.ITEM_FACE:   return L("Botões de ação", "Face buttons");
            case TouchControls.ITEM_L:      return "L";
            case TouchControls.ITEM_R:      return "R";
            case TouchControls.ITEM_SELECT: return "SELECT";
            case TouchControls.ITEM_START:  return "START";
            case TouchControls.ITEM_ANALOG: return L("Analógico", "Analog stick");
            case TouchControls.ITEM_MENU:   return L("Menu", "Menu");
            default: return id;
        }
    }

    private TextView text(String s, float sp, int color, boolean bold) {
        TextView t = new TextView(getContext());
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        t.setTypeface(Typeface.create(bold ? "sans-serif-medium" : "sans-serif", Typeface.NORMAL));
        return t;
    }

    private TextView footerButton(String label, boolean primary) {
        TextView t = text(label, 13.5f, primary ? C_ON_ACCENT : C_TEXT, true);
        t.setBackground(round(primary ? C_ACCENT : C_CTRL, 8, 0));
        t.setPadding(dp(14), dp(8), dp(14), dp(8));
        return t;
    }

    private GradientDrawable round(int fill, float radiusDp, int stroke) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusDp * mDp);
        if (stroke != 0) g.setStroke(Math.max(1, dp(1.2f)), stroke);
        return g;
    }

    /** Full-screen drawing & drag-handling layer behind the toolbar and footer. */
    private class OverlayView extends View {
        private final Paint mStrokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mSelStrokePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mSelFillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF mDrawRect = new RectF();

        private String mDraggingId = null;
        private int mActivePointerId = -1;
        private float mDragOffsetX = 0f;
        private float mDragOffsetY = 0f;

        OverlayView(Context ctx) {
            super(ctx);
            mStrokePaint.setStyle(Paint.Style.STROKE);
            mStrokePaint.setStrokeWidth(1.6f * mDp);
            mStrokePaint.setColor(Color.argb(190, 255, 255, 255));
            mStrokePaint.setPathEffect(new DashPathEffect(new float[]{6f * mDp, 4f * mDp}, 0f));

            mSelStrokePaint.setStyle(Paint.Style.STROKE);
            mSelStrokePaint.setStrokeWidth(2.4f * mDp);
            mSelStrokePaint.setColor(C_ACCENT);

            mSelFillPaint.setStyle(Paint.Style.FILL);
            mSelFillPaint.setColor(0x28E8913A);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            float pad = 4f * mDp;
            float corner = 10f * mDp;
            for (String id : TouchControls.ITEM_IDS) {
                RectF b = mControls.getItemBounds(id);
                boolean selected = id.equals(mSelectedId);
                boolean isCircle = TouchControls.ITEM_MENU.equals(id) || TouchControls.ITEM_ANALOG.equals(id);

                if (isCircle) {
                    float r = Math.max(b.width(), b.height()) * 0.5f + pad;
                    float cx = b.centerX();
                    float cy = b.centerY();
                    if (selected) {
                        canvas.drawCircle(cx, cy, r, mSelFillPaint);
                        canvas.drawCircle(cx, cy, r, mSelStrokePaint);
                    } else {
                        canvas.drawCircle(cx, cy, r, mStrokePaint);
                    }
                } else {
                    mDrawRect.set(b.left - pad, b.top - pad, b.right + pad, b.bottom + pad);
                    if (selected) {
                        canvas.drawRoundRect(mDrawRect, corner, corner, mSelFillPaint);
                        canvas.drawRoundRect(mDrawRect, corner, corner, mSelStrokePaint);
                    } else {
                        canvas.drawRoundRect(mDrawRect, corner, corner, mStrokePaint);
                    }
                }
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            int action = event.getActionMasked();
            switch (action) {
                case MotionEvent.ACTION_DOWN: {
                    float x = event.getX();
                    float y = event.getY();
                    String hit = mControls.hitTestItem(x, y);
                    selectItem(hit);
                    if (hit != null) {
                        mDraggingId = hit;
                        mActivePointerId = event.getPointerId(0);
                        mDragOffsetX = mControls.getItemCenterX(hit) - x;
                        mDragOffsetY = mControls.getItemCenterY(hit) - y;
                    } else {
                        mDraggingId = null;
                        mActivePointerId = -1;
                    }
                    return true;
                }

                case MotionEvent.ACTION_MOVE: {
                    if (mDraggingId != null && mActivePointerId != -1) {
                        int idx = event.findPointerIndex(mActivePointerId);
                        if (idx >= 0) {
                            float nx = event.getX(idx) + mDragOffsetX;
                            float ny = event.getY(idx) + mDragOffsetY;
                            mControls.setItemPosition(mDraggingId, nx, ny);
                            invalidate();
                        }
                    }
                    return true;
                }

                case MotionEvent.ACTION_POINTER_UP: {
                    int pid = event.getPointerId(event.getActionIndex());
                    if (pid == mActivePointerId) {
                        mDraggingId = null;
                        mActivePointerId = -1;
                    }
                    return true;
                }

                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    mDraggingId = null;
                    mActivePointerId = -1;
                    return true;
            }
            return true;
        }
    }
}
