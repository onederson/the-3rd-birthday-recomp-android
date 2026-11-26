package org.t3brecomp.port;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.SystemClock;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * The in-game settings screen: a native panel over the paused game (opened by the runtime through
 * GameActivity.showSettings with every setting as JSON). Changes go straight back to the runtime
 * with nativeSet(key, value) and apply on the game thread (settings_android.c / gui.c).
 *
 * Works by touch and by controller: instead of Android's view focus (hidden in touch mode, and
 * blind to the D-pad hats and sticks many pads send) the panel keeps its own cursor: a column (tabs
 * or settings) and an item, drawn highlighted while a controller is in use.
 */
public class SettingsPanel extends FrameLayout {
    public static native void nativeSet(String key, float value);

    /** Touch-control preferences live on the Java side (GameActivity applies them). */
    public interface Host {
        void onSettingsClosed();
        int  touchMode();                 // 0 auto, 1 always, 2 never
        float touchOpacity();             // 0.2 .. 1
        float touchSize();                // 0.7 .. 1.5
        float textScale();                // 1.0, 1.25, 1.5
        void setTouchMode(int m);
        void setTouchOpacity(float a);
        void setTouchSize(float s);
        void setTextScale(float s);
        void editTouchLayout();
        int[] refreshRates();             // the display's rates (Hz, rounded, ascending)
    }

    // palette: dark panel, the game's HUD orange as the accent
    static final int C_SCRIM = 0xD8090A0C, C_CARD = 0xFF15171B, C_NAV = 0xFF0F1114, C_LINE = 0xFF262A31;
    static final int C_TEXT = 0xFFECEEF1, C_SUB = 0xFF8F96A0, C_ACCENT = 0xFFE8913A, C_ON_ACCENT = 0xFF1B1207;
    static final int C_CTRL = 0xFF242830, C_HI = 0xFF1E2229, C_DANGER = 0xFFE5534B;

    private final Host mHost;
    private final float mDp;
    private final boolean mPt = "pt".equals(Locale.getDefault().getLanguage());

    private JSONObject mState = new JSONObject();
    private JSONObject mV = new JSONObject();

    private LinearLayout mNav, mContent;
    private ScrollView mScroll;
    private TextView mSubtitle;
    private final List<TextView> mTabViews = new ArrayList<>();
    private final List<Item> mItems = new ArrayList<>();
    private int mTab = 0;

    // controller cursor
    private boolean mPadMode = false;
    private int mCol = 1, mSel = 0;
    private long mNextRepeat = 0;
    private int mHeldDir = 0;

    private BindItem mCapture;             // waiting for a controller button
    private long mCaptureUntil;

    public SettingsPanel(Context ctx, Host host) {
        super(ctx);
        mHost = host;
        mDp = getResources().getDisplayMetrics().density;
        setBackgroundColor(C_SCRIM);
        setClickable(true);                // touches never reach the game under the panel
        setFocusable(true);
        setFocusableInTouchMode(true);
        setDefaultFocusHighlightEnabled(false);   // the panel draws its own cursor
        build();
    }

    String L(String pt, String en) { return mPt ? pt : en; }
    int dp(float v) { return Math.round(v * mDp); }

    // ------------------------------------------------------------------------------ layout

    private void build() {
        LinearLayout card = new LinearLayout(getContext());
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(round(C_CARD, 16, C_LINE));
        card.setClipToOutline(true);
        LayoutParams clp = new LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        clp.setMargins(dp(14), dp(10), dp(14), dp(10));
        addView(card, clp);

        // header: title, status, Continue
        LinearLayout head = new LinearLayout(getContext());
        head.setOrientation(LinearLayout.HORIZONTAL);
        head.setGravity(Gravity.CENTER_VERTICAL);
        head.setPadding(dp(20), dp(10), dp(12), dp(10));
        LinearLayout titles = new LinearLayout(getContext());
        titles.setOrientation(LinearLayout.VERTICAL);
        TextView title = text(L("Configurações", "Settings"), 20, C_TEXT, true);
        mSubtitle = text("", 12, C_SUB, false);
        titles.addView(title);
        titles.addView(mSubtitle);
        head.addView(titles, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        TextView resume = text(L("Continuar", "Resume") + "  ▶", 15, C_ON_ACCENT, true);
        resume.setBackground(round(C_ACCENT, 10, 0));
        resume.setPadding(dp(18), dp(9), dp(18), dp(9));
        resume.setOnClickListener(v -> close());
        head.addView(resume);
        card.addView(head);
        card.addView(line(), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)));

        // body: tabs | settings
        LinearLayout body = new LinearLayout(getContext());
        body.setOrientation(LinearLayout.HORIZONTAL);
        card.addView(body, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));

        ScrollView navScroll = new ScrollView(getContext());
        navScroll.setBackgroundColor(C_NAV);
        navScroll.setVerticalScrollBarEnabled(false);
        mNav = new LinearLayout(getContext());
        mNav.setOrientation(LinearLayout.VERTICAL);
        mNav.setPadding(dp(8), dp(10), dp(8), dp(10));
        navScroll.addView(mNav);
        float ts = mHost.textScale();
        body.addView(navScroll, new LinearLayout.LayoutParams(
                dp(176 * (1f + 0.3f * Math.max(0f, ts - 1f))), ViewGroup.LayoutParams.MATCH_PARENT));
        body.addView(line(), new LinearLayout.LayoutParams(dp(1), ViewGroup.LayoutParams.MATCH_PARENT));

        mScroll = new ScrollView(getContext());
        mScroll.setFillViewport(true);
        mContent = new LinearLayout(getContext());
        mContent.setOrientation(LinearLayout.VERTICAL);
        mContent.setPadding(dp(18), dp(6), dp(18), dp(18));
        mScroll.addView(mContent);
        body.addView(mScroll, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1));

        String[] tabs = {
            L("Gráficos", "Graphics"), L("Câmera", "Camera"), L("Controles", "Controls"),
            L("Trapaças", "Cheats"), L("Sistema", "System")
        };
        for (int i = 0; i < tabs.length; i++) {
            final int t = i;
            TextView tv = text(tabs[i], 15, C_SUB, true);
            tv.setPadding(dp(14), dp(11), dp(10), dp(11));
            tv.setOnClickListener(v -> { touchMode(); selectTab(t); });
            mNav.addView(tv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            mTabViews.add(tv);
        }
    }

    /** Opens with the runtime's settings (JSON from gui.c settings_json). */
    public void open(String json) {
        try {
            mState = new JSONObject(json);
            mV = mState.getJSONObject("v");
        } catch (Exception e) {
            mState = new JSONObject(); mV = new JSONObject();
        }
        updateSubtitle();
        mCapture = null;
        mCol = 1; mSel = 0;
        selectTab(mTab);
        setVisibility(VISIBLE);
        requestFocus();
    }

    private void updateSubtitle() {
        String upd = mState.optString("upd", "");
        mSubtitle.setText(L("Jogo pausado", "Game paused") + "  ·  v" + mState.optString("ver", "?")
                + (upd.isEmpty() ? "" : "  ·  " + L("atualização disponível: ", "update available: ") + upd));
    }

    private void rebuild() {
        int savedTab = mTab, savedCol = mCol, savedSel = mSel;
        int scrollY = mScroll != null ? mScroll.getScrollY() : 0;
        removeAllViews();
        mTabViews.clear();
        build();
        updateSubtitle();
        mCol = savedCol;
        mSel = savedSel;
        selectTab(savedTab);
        if (scrollY > 0) mScroll.post(() -> mScroll.scrollTo(0, scrollY));
    }

    public boolean isOpen() { return getVisibility() == VISIBLE; }

    public void close() {
        if (!isOpen()) return;
        mCapture = null;
        setVisibility(GONE);
        nativeSet("close", 0);
        mHost.onSettingsClosed();
    }

    private void selectTab(int t) {
        mTab = t;
        for (int i = 0; i < mTabViews.size(); i++) {
            TextView tv = mTabViews.get(i);
            boolean on = i == t;
            tv.setTextColor(on ? C_TEXT : C_SUB);
            tv.setBackground(on ? tabBg(true, mPadMode && mCol == 0) : tabBg(false, false));
        }
        mItems.clear();
        mContent.removeAllViews();
        switch (t) {
            case 0: pageGraphics(); break;
            case 1: pageCamera(); break;
            case 2: pageControls(); break;
            case 3: pageCheats(); break;
            default: pageSystem(); break;
        }
        if (mSel >= mItems.size()) mSel = Math.max(0, mItems.size() - 1);
        mScroll.scrollTo(0, 0);
        refreshCursor();
    }

    // ------------------------------------------------------------------------------ pages

    private void pageGraphics() {
        section(L("Imagem", "Image"));
        int now = mState.optInt("scale_now", 2);
        choice("res", L("Resolução interna", "Internal resolution"),
               () -> {
                   int res = mV.optInt("res");
                   String d = res == 0
                       ? L("Automático escolhe pelo aparelho (" + now + "x ao abrir o menu). Muda na hora.",
                           "Auto picks one for this device (" + now + "x when the menu opened). Applies at once.")
                       : L(res + "x = " + (480 * res) + "×" + (272 * res) + ".",
                           res + "x = " + (480 * res) + "×" + (272 * res) + ".");
                   return d + "\n" + deviceAdvice();
               },
               new String[]{ L("Auto", "Auto"), "1x", "2x", "3x", "4x" }, new int[]{ 0, 1, 2, 3, 4 });
        choice("wide", L("Proporção", "Aspect ratio"),
               () -> L("Preencher mostra mais cena nas laterais.", "Fill shows more of the scene at the sides."),
               new String[]{ L("Original", "Original"), L("Preencher a tela", "Fill the screen") }, null);
        toggle("hudedges", L("HUD nas bordas (experimental)", "HUD at the screen edges (experimental)"),
               L("Com Preencher a tela, leva vida, arma e radar para os cantos. Pode partir caixas de diálogo e menus ao meio.",
                 "With Fill the screen, moves health, weapon and radar to the corners. Can split dialogue boxes and menus apart."));
        {
            // 30 = the game's own frames; 60 and up add in-between frames, up to the display's rate
            java.util.ArrayList<Integer> r = new java.util.ArrayList<>();
            r.add(30); r.add(60);
            for (int hz : mHost.refreshRates()) if (hz > 62 && !r.contains(hz)) r.add(hz);
            int[] vals = new int[r.size()];
            String[] labels = new String[r.size()];
            for (int i = 0; i < vals.length; i++) { vals[i] = r.get(i); labels[i] = String.valueOf(vals[i]); }
            labels[0] = L("30 (original)", "30 (original)");
            choice("fps", L("Quadros por segundo", "Frame rate"),
                   () -> {
                       int f = mV.optInt("fps");
                       String live = liveFps(f);
                       if (f <= 30) return L("Os 30 quadros do próprio jogo.", "The game's own 30 frames.") + live;
                       if (f <= 60) return L("Cria quadros intermediários. Se o aparelho não acompanhar, baixa sozinho.",
                                             "Adds in-between frames. Lowers itself if the device can't keep up.") + live;
                       return L("A tela passa para " + f + " Hz e o jogo cria vários quadros intermediários por quadro. Se o aparelho não acompanhar, baixa sozinho (" + f + " → 120 → 90 → 60) e tenta subir de novo.",
                                "The display switches to " + f + " Hz and the game makes several in-between frames per frame. If the device can't keep up it steps down on its own and tries again later.") + live;
                   },
                   labels, vals);
        }
        section(L("Efeitos e texturas", "Effects and textures"));
        toggle("glow", L("Brilho (bloom)", "Glow (bloom)"), L("O efeito de luz original do jogo.", "The game's own light glow."));
        String[] filt = { L("Do jogo", "As the game sets"), L("Nítido", "Sharp"), L("Suave", "Smooth") };
        choice("texfilt", L("Filtro de texturas 3D", "3D texture filtering"), null, filt, null);
        choice("uifilt", L("Filtro do HUD e menus", "HUD and menu filtering"), null, filt, null);
        choice("upscale", L("Ampliar texturas (xBRZ)", "Texture upscaling (xBRZ)"),
               () -> L("Texturas mais nítidas; custa CPU quando carregam.", "Sharper textures; costs CPU when they load."),
               new String[]{ L("Desligado", "Off"), "2x", "3x", "4x" }, new int[]{ 1, 2, 3, 4 });
        section(L("Tela", "Screen"));
        toggle("showfps", L("Mostrar FPS", "Show FPS counter"), null);
    }

    private void pageCamera() {
        section(L("Câmera", "Camera"));
        choice("camstyle", L("Estilo", "Style"),
               () -> {
                   switch (mV.optInt("camstyle")) {
                       case 1: return L("Por cima do ombro, olhar livre.", "Over the shoulder, free look.");
                       case 2: return L("Aya no centro da tela, olhar livre.", "Aya in the middle, free look.");
                       default: return L("Órbita original, volta para trás da Aya.", "The original orbit, returns behind Aya.");
                   }
               },
               new String[]{ L("Clássica", "Classic"), L("Moderna", "Modern"), L("Centralizada", "Centred") }, null);
        slider("camspeed", L("Velocidade", "Speed"), 0.25f, 3.0f, 0.05f, v -> String.format(Locale.US, "%.2fx", v));
        toggle("invx", L("Inverter horizontal", "Invert left/right"), null);
        toggle("invy", L("Inverter vertical", "Invert up/down"), null);
        toggle("recenter", L("Voltar para trás da Aya", "Return behind Aya"),
               L("A câmera se ajeita sozinha quando você anda.", "The camera swings back as you walk."));
        section(L("Mira e movimento", "Aim and movement"));
        toggle("freeaim", L("Mira livre", "Free aim"),
               L("Com L apertado, o analógico direito move a mira.", "While L is held, the right stick turns the aim."));
        choice("analog", L("Analógico esquerdo", "Left stick"),
               () -> L("Total: corre exatamente para onde você aponta.", "Full: runs exactly where you point."),
               new String[]{ L("Original", "Original"), L("Analógico total", "Full analog") }, null);
    }

    private void pageControls() {
        section(L("Controles na tela", "On-screen controls"));
        localChoice(L("Exibir", "Show"),
                L("Automático some quando um controle físico é usado.", "Auto hides them when a controller is used."),
                new String[]{ L("Automático", "Auto"), L("Sempre", "Always"), L("Nunca", "Never") },
                mHost.touchMode(), mHost::setTouchMode);
        localSlider(L("Opacidade", "Opacity"), 0.2f, 1.0f, 0.05f, mHost.touchOpacity(),
                v -> Math.round(v * 100) + "%", mHost::setTouchOpacity);
        localSlider(L("Tamanho", "Size"), 0.7f, 1.5f, 0.05f, mHost.touchSize(),
                v -> Math.round(v * 100) + "%", mHost::setTouchSize);
        action(L("Editar layout", "Edit layout"), false, mHost::editTouchLayout);

        section(L("Controle físico", "Controller"));
        if (!controllerConnected())
            note(L("Nenhum controle conectado. Conecte um para trocar os botões.",
                   "No controller connected. Connect one to change its buttons."));
        slider("deadzone_l", L("Zona morta: analógico esquerdo", "Deadzone: left stick"), 0f, 0.6f, 0.01f,
               v -> Math.round(v * 100) + "%");
        slider("deadzone_r", L("Zona morta: analógico direito", "Deadzone: right stick"), 0f, 0.6f, 0.01f,
               v -> Math.round(v * 100) + "%");
        toggle("bumpers", L("LB / RB também como L / R", "LB / RB also act as L / R"), null);

        section(L("Botões", "Buttons"));
        note(L("Toque em um botão (ou aperte A) e depois aperte o botão novo no controle.",
               "Tap a binding (or press A), then press the new button on the controller."));
        JSONArray binds = mState.optJSONArray("binds");
        String[] show = { "cross", "circle", "square", "triangle", "l", "r", "start", "select",
                          "dpad_up", "dpad_down", "dpad_left", "dpad_right", "camera_reset" };
        if (binds != null)
            for (String id : show)
                for (int i = 0; i < binds.length(); i++) {
                    JSONObject b = binds.optJSONObject(i);
                    if (b != null && id.equals(b.optString("id"))) bind(b);
                }
        action(L("Restaurar botões padrão", "Reset buttons to default"), false, () -> {
            nativeSet("bind_reset", 0);
            JSONArray bs = mState.optJSONArray("binds");
            int[] def = { 0, 1, 2, 3, 100, 101, 6, 4, 11, 12, 13, 14, -1, -1, -1, -1, -1, -1, -1, -1, 8 };
            if (bs != null) for (int i = 0; i < bs.length() && i < def.length; i++)
                try { bs.getJSONObject(i).put("pad", def[i]); } catch (Exception ignored) { }
            try { mV.put("bumpers", 1); mV.put("deadzone_l", 0.2); mV.put("deadzone_r", 0.2); } catch (Exception ignored) { }
            selectTab(mTab);
        });
    }

    private void pageCheats() {
        section(L("Trapaças", "Cheats"));
        note(L("Ficam ligadas até você desligar (salvas em cheats.cfg).", "They stay on until you switch them off (cheats.cfg)."));
        JSONArray cs = mState.optJSONArray("cheats");
        if (cs != null)
            for (int i = 0; i < cs.length(); i++) {
                JSONObject c = cs.optJSONObject(i);
                if (c == null) continue;
                String id = c.optString("id");
                String label;
                switch (id) {
                    case "no_damage": label = L("Sem dano (vida infinita)", "No damage (infinite health)"); break;
                    case "inf_ammo": label = L("Munição infinita", "Infinite ammo"); break;
                    case "inf_grenades": label = L("Granadas infinitas", "Infinite grenades"); break;
                    case "inf_liberation": label = L("Liberation infinita", "Infinite Liberation"); break;
                    case "max_bp": label = L("BP máximo (999.999)", "Max BP (999,999)"); break;
                    default: label = id;
                }
                cheat(c, label);
            }
        action(L("Desligar todas", "All off"), false, () -> {
            nativeSet("cheats_off", 0);
            JSONArray a = mState.optJSONArray("cheats");
            if (a != null) for (int i = 0; i < a.length(); i++)
                try { a.getJSONObject(i).put("on", 0); } catch (Exception ignored) { }
            selectTab(mTab);
        });
    }

    private void pageSystem() {
        section(L("Jogo", "Game"));
        toggle("skipintro", L("Pular abertura ao iniciar", "Skip the intro at start"), null);
        choice("prompts", L("Ícones de botões", "Button prompts"), null,
               new String[]{ L("PSP (original)", "PSP (original)"), "Xbox" }, null);
        toggle("update", L("Procurar atualizações ao iniciar", "Check for updates at start"), null);
        float ts = mHost.textScale();
        int curScale = ts < 1.125f ? 0 : ts > 1.375f ? 2 : 1;
        localChoice(L("Tamanho do texto", "Text size"), null,
                new String[]{ L("Pequeno", "Small"), L("Médio", "Medium"), L("Grande", "Large") },
                curScale, i -> {
                    float s = i == 0 ? 1.0f : i == 2 ? 1.5f : 1.25f;
                    mHost.setTextScale(s);
                    nativeSet("textsize", s);
                    rebuild();
                });
        section(L("Ações", "Actions"));
        action(L("Salvar captura de tela", "Save a screenshot"), false, () -> {
            nativeSet("shot", 0);
            android.widget.Toast.makeText(getContext(), L("Captura salva", "Screenshot saved"),
                    android.widget.Toast.LENGTH_SHORT).show();
        });
        final ActionItem[] quit = new ActionItem[1];
        quit[0] = action(L("Sair do jogo", "Quit the game"), true, () -> {
            if (!quit[0].armed) {
                quit[0].armed = true;
                quit[0].label.setText(L("Toque de novo para sair (progresso não salvo é perdido)",
                                        "Press again to quit (unsaved progress is lost)"));
            } else nativeSet("quit", 0);
        });
    }

    // ------------------------------------------------------------------------------ rows

    interface Desc { String get(); }
    interface Fmt { String f(float v); }
    interface IntSink { void set(int v); }
    interface FloatSink { void set(float v); }

    abstract class Item {
        View view;
        void activate() { }
        boolean adjust(int dir) { return false; }
        void refresh() { }
    }

    private void set(String key, float v) {
        try { mV.put(key, (double) v); } catch (Exception ignored) { }
        nativeSet(key, v);
    }

    private LinearLayout rowBox() {
        LinearLayout r = new LinearLayout(getContext());
        r.setOrientation(LinearLayout.VERTICAL);
        r.setPadding(dp(14), dp(10), dp(14), dp(10));
        r.setMinimumHeight(dp(52 * mHost.textScale()));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(2);
        mContent.addView(r, lp);
        return r;
    }

    private void section(String s) {
        TextView t = text(s.toUpperCase(Locale.ROOT), 11.5f, C_ACCENT, true);
        t.setLetterSpacing(0.08f);
        t.setPadding(dp(14), dp(18), dp(14), dp(4));
        mContent.addView(t);
    }

    private void note(String s) {
        TextView t = text(s, 12.5f, C_SUB, false);
        t.setPadding(dp(14), dp(2), dp(14), dp(6));
        mContent.addView(t);
    }

    /** title (+ description) on the left, a control on the right */
    private LinearLayout titled(LinearLayout row, String title, String desc, View right, TextView[] descOut) {
        LinearLayout line = new LinearLayout(getContext());
        line.setOrientation(LinearLayout.HORIZONTAL);
        line.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout texts = new LinearLayout(getContext());
        texts.setOrientation(LinearLayout.VERTICAL);
        texts.addView(text(title, 15, C_TEXT, false));
        TextView d = text(desc == null ? "" : desc, 12.5f, C_SUB, false);
        d.setVisibility(desc == null || desc.isEmpty() ? GONE : VISIBLE);
        texts.addView(d);
        if (descOut != null) descOut[0] = d;
        line.addView(texts, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        if (right != null) {
            LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            rp.leftMargin = dp(16);
            line.addView(right, rp);
        }
        row.addView(line);
        return line;
    }

    private void toggle(String key, String title, String desc) {
        LinearLayout row = rowBox();
        Switch sw = new Switch(getContext());
        titled(row, title, desc, sw, null);
        Item it = new Item() {
            void refresh() { sw.setOn(mV.optInt(key) != 0); }
            void activate() { set(key, mV.optInt(key) != 0 ? 0 : 1); refresh(); }
            boolean adjust(int dir) { int want = dir > 0 ? 1 : 0; if (mV.optInt(key) != want) activate(); return true; }
        };
        add(it, row);
    }

    /** What this device handles, measured on a Snapdragon 888 (Adreno 660); modest GPUs get the
     *  1x advice the auto resolution picks for them. */
    private String deviceAdvice() {
        if (mV.optInt("gpu_modest") != 0)
            return L("Neste aparelho: 1x e 60 fps. Acima disso o jogo tende a ficar lento.",
                     "On this device: 1x and 60 fps. Above that the game tends to slow down.");
        // measured on a Snapdragon 888 in the heaviest street scenes: every in-between frame is a
        // full redraw at the chosen resolution, so the GPU cost grows with both settings
        return L("Neste aparelho (recomendado): 144 fps em 1x · 90 a 120 fps em 2x (144 só em cenas leves) · 60 fps em 3x e 4x. "
                 + "Se não aguentar, o jogo baixa sozinho e volta a subir quando der. Celular quente baixa mais. xBRZ 4x pesa ainda mais.",
                 "On this device (recommended): 144 fps at 1x · 90 to 120 fps at 2x (144 only in light scenes) · 60 fps at 3x and 4x. "
                 + "If it can't keep up, the game lowers it and raises it again when it can. A hot phone lowers it more. xBRZ 4x adds more.");
    }

    /** The rate actually reaching the screen when the menu opened, and whether the device held the choice. */
    private String liveFps(int want) {
        int shown = mV.optInt("perf_fps"), cap = mV.optInt("perf_cap");
        if (shown <= 0) return "";
        String s = L("\nAgora: " + shown + " fps na tela.", "\nNow: " + shown + " fps on screen.");
        if (want > 60 && cap > 0 && cap < want - 5) {
            int res = mV.optInt("res");
            s += L(" O aparelho não aguentou " + want + " e baixou para " + cap + "."
                     + (res == 0 || res > 2 ? " Para chegar a " + want + ", use 2x." : " Tente uma resolução menor ou desligue o xBRZ."),
                   " The device couldn't hold " + want + " and dropped to " + cap + "."
                     + (res == 0 || res > 2 ? " For " + want + ", use 2x." : " Try a lower resolution or turn off xBRZ."));
        }
        return s;
    }

    private void choice(String key, String title, Desc desc, String[] labels, int[] values) {
        LinearLayout row = rowBox();
        TextView[] d = new TextView[1];
        titled(row, title, desc == null ? null : desc.get(), null, d);
        Segmented seg = new Segmented(labels);
        LinearLayout.LayoutParams sp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(36 * mHost.textScale()));
        sp.topMargin = dp(8);
        row.addView(seg, sp);
        final int[] vals = values != null ? values : seq(labels.length);
        Item it = new Item() {
            int index() { int v = mV.optInt(key); for (int i = 0; i < vals.length; i++) if (vals[i] == v) return i; return 0; }
            void refresh() {
                seg.setSelected(index());
                if (desc != null) { String s = desc.get(); d[0].setText(s); d[0].setVisibility(s.isEmpty() ? GONE : VISIBLE); }
            }
            void pick(int i) { set(key, vals[i]); refresh(); }
            void activate() { pick((index() + 1) % vals.length); }
            boolean adjust(int dir) { int i = index() + dir; if (i < 0 || i >= vals.length) return true; pick(i); return true; }
        };
        seg.listener = i -> { touchMode(); set(key, vals[i]); it.refresh(); select(it); };
        add(it, row);
    }

    private void localChoice(String title, String desc, String[] labels, int cur, IntSink sink) {
        LinearLayout row = rowBox();
        titled(row, title, desc, null, null);
        Segmented seg = new Segmented(labels);
        LinearLayout.LayoutParams sp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(36 * mHost.textScale()));
        sp.topMargin = dp(8);
        row.addView(seg, sp);
        final int[] val = { cur };
        Item it = new Item() {
            void refresh() { seg.setSelected(val[0]); }
            void pick(int i) { val[0] = i; sink.set(i); refresh(); }
            void activate() { pick((val[0] + 1) % labels.length); }
            boolean adjust(int dir) { int i = val[0] + dir; if (i >= 0 && i < labels.length) pick(i); return true; }
        };
        seg.listener = i -> { touchMode(); val[0] = i; select(it); sink.set(i); it.refresh(); };
        add(it, row);
    }

    private void slider(String key, String title, float min, float max, float step, Fmt fmt) {
        sliderImpl(title, min, max, step, fmt, (float) mV.optDouble(key, min), v -> set(key, v));
    }

    private void localSlider(String title, float min, float max, float step, float cur, Fmt fmt, FloatSink sink) {
        sliderImpl(title, min, max, step, fmt, cur, sink);
    }

    private void sliderImpl(String title, float min, float max, float step, Fmt fmt, float cur, FloatSink sink) {
        LinearLayout row = rowBox();
        TextView value = text("", 14, C_ACCENT, true);
        titled(row, title, null, value, null);
        SeekBar sb = new SeekBar(getContext());
        final int steps = Math.round((max - min) / step);
        sb.setMax(steps);
        sb.setProgressTintList(ColorStateList.valueOf(C_ACCENT));
        sb.setThumbTintList(ColorStateList.valueOf(C_ACCENT));
        sb.setProgressBackgroundTintList(ColorStateList.valueOf(0xFF4A505A));
        sb.setPadding(dp(4), dp(6), dp(4), dp(2));
        row.addView(sb, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(32)));
        final float[] val = { cur };
        Item it = new Item() {
            void refresh() {
                sb.setProgress(Math.round((val[0] - min) / step));
                value.setText(fmt.f(val[0]));
            }
            boolean adjust(int dir) {
                int p = Math.max(0, Math.min(steps, sb.getProgress() + dir));
                val[0] = min + p * step; sink.set(val[0]); refresh(); return true;
            }
            void activate() { adjust(1); }
        };
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar s, int p, boolean user) {
                if (!user) return;
                val[0] = min + p * step;
                value.setText(fmt.f(val[0]));
                sink.set(val[0]);
            }
            public void onStartTrackingTouch(SeekBar s) { touchMode(); select(it); }
            public void onStopTrackingTouch(SeekBar s) { }
        });
        add(it, row);
    }

    class ActionItem extends Item { TextView label; boolean armed; }

    private ActionItem action(String title, boolean danger, Runnable run) {
        LinearLayout row = rowBox();
        ActionItem it = new ActionItem() { void activate() { run.run(); } };
        TextView t = text(title, 15, danger ? C_DANGER : C_ACCENT, true);
        it.label = t;
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.addView(t);
        add(it, row);
        return it;
    }

    private void cheat(JSONObject c, String label) {
        LinearLayout row = rowBox();
        Switch sw = new Switch(getContext());
        boolean ok = c.optInt("ok", 1) != 0;
        titled(row, label, ok ? null : L("Prepare o jogo novamente para usar.", "Prepare the game again to use it."), sw, null);
        row.setAlpha(ok ? 1f : 0.45f);
        Item it = new Item() {
            void refresh() { sw.setOn(c.optInt("on") != 0); }
            void activate() {
                if (!ok) return;
                int v = c.optInt("on") != 0 ? 0 : 1;
                try { c.put("on", v); } catch (Exception ignored) { }
                nativeSet("cheat:" + c.optInt("i"), v);
                refresh();
            }
            boolean adjust(int dir) { if ((c.optInt("on") != 0) != (dir > 0)) activate(); return true; }
        };
        add(it, row);
    }

    class BindItem extends Item {
        JSONObject b; TextView chip;
        void refresh() {
            boolean cap = mCapture == this;
            chip.setText(cap ? L("Aperte um botão…", "Press a button…") : padName(b.optInt("pad", -1)));
            chip.setTextColor(cap ? C_ACCENT : C_TEXT);
            chip.setBackground(cap ? round(C_CTRL, 8, C_ACCENT) : round(C_CTRL, 8, 0));
        }
        void activate() {
            if (mCapture == this) { mCapture = null; refresh(); return; }
            BindItem old = mCapture;
            mCapture = this; mCaptureUntil = SystemClock.uptimeMillis() + 8000;
            if (old != null) old.refresh();
            refresh();
            postDelayed(() -> { if (mCapture == this && SystemClock.uptimeMillis() >= mCaptureUntil) { mCapture = null; refresh(); } }, 8100);
        }
        void assign(int pad) {
            JSONArray bs = mState.optJSONArray("binds");
            if (bs != null && pad >= 0)        // one action per button, as the runtime does
                for (int i = 0; i < bs.length(); i++) {
                    JSONObject o = bs.optJSONObject(i);
                    if (o != null && o != b && o.optInt("pad", -1) == pad) try { o.put("pad", -1); } catch (Exception ignored) { }
                }
            try { b.put("pad", pad); } catch (Exception ignored) { }
            nativeSet("bind:" + b.optInt("i"), pad);
            mCapture = null;
            for (Item i : mItems) i.refresh();
        }
    }

    private void bind(JSONObject b) {
        LinearLayout row = rowBox();
        BindItem it = new BindItem();
        it.b = b;
        it.chip = text("", 14, C_TEXT, true);
        it.chip.setGravity(Gravity.CENTER);
        it.chip.setMinWidth(dp(120 * mHost.textScale()));
        it.chip.setPadding(dp(12), dp(7), dp(12), dp(7));
        it.chip.setOnClickListener(v -> { touchMode(); select(it); it.activate(); });
        TextView clear = text("✕", 15, C_SUB, true);
        clear.setPadding(dp(12), dp(6), dp(4), dp(6));
        clear.setOnClickListener(v -> { touchMode(); it.assign(-1); });
        LinearLayout right = new LinearLayout(getContext());
        right.setGravity(Gravity.CENTER_VERTICAL);
        right.addView(it.chip);
        right.addView(clear);
        titled(row, actionName(b.optString("id")), null, right, null);
        add(it, row);
    }

    private void add(Item it, View row) {
        it.view = row;
        final int idx = mItems.size();
        mItems.add(it);
        row.setOnClickListener(v -> { touchMode(); mCol = 1; mSel = idx; refreshCursor(); it.activate(); });
        it.refresh();
    }

    private void select(Item it) {
        int i = mItems.indexOf(it);
        if (i >= 0) { mCol = 1; mSel = i; refreshCursor(); }
    }

    // ------------------------------------------------------------------------------ cursor

    private void touchMode() {
        if (!mPadMode) return;
        mPadMode = false;
        refreshCursor();
    }

    private void refreshCursor() {
        for (int i = 0; i < mItems.size(); i++) {
            boolean hi = mPadMode && mCol == 1 && i == mSel;
            mItems.get(i).view.setBackground(hi ? round(C_HI, 10, C_ACCENT) : round(0x00000000, 10, 0));
        }
        for (int i = 0; i < mTabViews.size(); i++)
            mTabViews.get(i).setBackground(tabBg(i == mTab, mPadMode && mCol == 0 && i == mTab));
        if (mPadMode && mCol == 1 && mSel < mItems.size()) {
            View v = mItems.get(mSel).view;
            int top = v.getTop(), bottom = v.getBottom(), sy = mScroll.getScrollY(), h = mScroll.getHeight();
            if (top < sy + dp(8)) mScroll.smoothScrollTo(0, Math.max(0, top - dp(40)));
            else if (bottom > sy + h - dp(8)) mScroll.smoothScrollTo(0, bottom - h + dp(16));
        }
    }

    /** dir: 0 up, 1 down, 2 left, 3 right */
    private void move(int dir) {
        if (!mPadMode) { mPadMode = true; refreshCursor(); return; }   // first press only shows the cursor
        if (mCol == 0) {
            if (dir == 0 && mTab > 0) { selectTab(mTab - 1); mSel = 0; }
            else if (dir == 1 && mTab < mTabViews.size() - 1) { selectTab(mTab + 1); mSel = 0; }
            else if (dir == 3 && !mItems.isEmpty()) mCol = 1;
        } else {
            if (dir == 0 && mSel > 0) mSel--;
            else if (dir == 1 && mSel < mItems.size() - 1) mSel++;
            else if (dir == 2 || dir == 3) {
                Item it = mSel < mItems.size() ? mItems.get(mSel) : null;
                if (it == null || !it.adjust(dir == 3 ? 1 : -1)) { if (dir == 2) mCol = 0; }
            }
        }
        refreshCursor();
    }

    private void confirm() {
        if (!mPadMode) { mPadMode = true; refreshCursor(); return; }
        if (mCol == 0) { mCol = 1; mSel = 0; refreshCursor(); return; }
        if (mSel < mItems.size()) mItems.get(mSel).activate();
    }

    /** All key input while the panel is open (GameActivity routes it here). */
    public boolean handleKey(KeyEvent e) {
        int code = e.getKeyCode();
        if (mCapture != null && e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) {
            int pad = padFromKey(code);
            if (pad >= 0 && isFromController(e)) { mCapture.assign(pad); return true; }
            if (code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_ESCAPE) {
                BindItem c = mCapture; mCapture = null; c.refresh(); return true;
            }
            return true;
        }
        if (e.getAction() != KeyEvent.ACTION_DOWN) return true;
        switch (code) {
            case KeyEvent.KEYCODE_DPAD_UP: move(0); return true;
            case KeyEvent.KEYCODE_DPAD_DOWN: move(1); return true;
            case KeyEvent.KEYCODE_DPAD_LEFT: move(2); return true;
            case KeyEvent.KEYCODE_DPAD_RIGHT: move(3); return true;
            case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER: case KeyEvent.KEYCODE_SPACE:
                if (e.getRepeatCount() == 0) confirm(); return true;
            case KeyEvent.KEYCODE_BUTTON_L1:
                if (mTab > 0) { mSel = 0; selectTab(mTab - 1); } return true;
            case KeyEvent.KEYCODE_BUTTON_R1:
                if (mTab < mTabViews.size() - 1) { mSel = 0; selectTab(mTab + 1); } return true;
            case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_ESCAPE: case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_BUTTON_START: case KeyEvent.KEYCODE_MENU:
                if (e.getRepeatCount() == 0) close(); return true;
            default: return true;              // nothing reaches the paused game
        }
    }

    /** Sticks, D-pad hats and triggers (many controllers send these as motion, not keys). */
    public boolean handleMotion(MotionEvent e) {
        if ((e.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK) return false;
        if (mCapture != null) {
            float lt = Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE));
            float rt = Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS));
            float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X), hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
            if (lt > 0.6f) mCapture.assign(100);
            else if (rt > 0.6f) mCapture.assign(101);
            else if (hy < -0.5f) mCapture.assign(11);
            else if (hy > 0.5f) mCapture.assign(12);
            else if (hx < -0.5f) mCapture.assign(13);
            else if (hx > 0.5f) mCapture.assign(14);
            return true;
        }
        float x = e.getAxisValue(MotionEvent.AXIS_HAT_X), y = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        if (Math.abs(x) < 0.5f && Math.abs(y) < 0.5f) {
            x = e.getAxisValue(MotionEvent.AXIS_X); y = e.getAxisValue(MotionEvent.AXIS_Y);
        }
        int dir = Math.abs(y) >= Math.abs(x) ? (y < -0.6f ? 0 : y > 0.6f ? 1 : -1)
                                              : (x < -0.6f ? 2 : x > 0.6f ? 3 : -1);
        long now = SystemClock.uptimeMillis();
        if (dir < 0) { mHeldDir = -1; return true; }
        if (dir != mHeldDir) { mHeldDir = dir; mNextRepeat = now + 380; move(dir); }
        else if (now >= mNextRepeat) { mNextRepeat = now + 110; move(dir); }
        return true;
    }

    @Override
    public boolean onInterceptTouchEvent(MotionEvent ev) {
        if (ev.getActionMasked() == MotionEvent.ACTION_DOWN) {
            touchMode();
            if (mCapture != null && !insideCaptureChip(ev)) { BindItem c = mCapture; mCapture = null; c.refresh(); }
        }
        return false;
    }

    private boolean insideCaptureChip(MotionEvent ev) {
        if (mCapture == null) return false;
        int[] loc = new int[2];
        mCapture.chip.getLocationOnScreen(loc);
        float x = ev.getRawX(), y = ev.getRawY();
        return x >= loc[0] && x <= loc[0] + mCapture.chip.getWidth() && y >= loc[1] && y <= loc[1] + mCapture.chip.getHeight();
    }

    // ------------------------------------------------------------------------------ controller names

    private static boolean isFromController(KeyEvent e) {
        int s = e.getSource();
        return (s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
            || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
            || (s & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD && e.getDevice() != null && !e.getDevice().isVirtual();
    }

    /** Android key code -> SDL_GamepadButton (100 / 101: left / right trigger), -1 if none. */
    static int padFromKey(int code) {
        switch (code) {
            case KeyEvent.KEYCODE_BUTTON_A: return 0;
            case KeyEvent.KEYCODE_BUTTON_B: return 1;
            case KeyEvent.KEYCODE_BUTTON_X: return 2;
            case KeyEvent.KEYCODE_BUTTON_Y: return 3;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return 4;
            case KeyEvent.KEYCODE_BUTTON_MODE: return 5;
            case KeyEvent.KEYCODE_BUTTON_START: return 6;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return 7;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return 8;
            case KeyEvent.KEYCODE_BUTTON_L1: return 9;
            case KeyEvent.KEYCODE_BUTTON_R1: return 10;
            case KeyEvent.KEYCODE_DPAD_UP: return 11;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 12;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 13;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 14;
            case KeyEvent.KEYCODE_BUTTON_L2: return 100;
            case KeyEvent.KEYCODE_BUTTON_R2: return 101;
            default: return -1;
        }
    }

    String padName(int pad) {
        switch (pad) {
            case 0: return "A"; case 1: return "B"; case 2: return "X"; case 3: return "Y";
            case 4: return "View"; case 5: return "Guide"; case 6: return "Menu";
            case 7: return "L3"; case 8: return "R3"; case 9: return "LB"; case 10: return "RB";
            case 11: return "D-pad ↑"; case 12: return "D-pad ↓";
            case 13: return "D-pad ←"; case 14: return "D-pad →";
            case 100: return "LT"; case 101: return "RT";
            default: return L("— nenhum —", "— none —");
        }
    }

    String actionName(String id) {
        switch (id) {
            case "cross": return "✕  " + L("Xis", "Cross");
            case "circle": return "◯  " + L("Círculo", "Circle");
            case "square": return "□  " + L("Quadrado", "Square");
            case "triangle": return "△  " + L("Triângulo", "Triangle");
            case "l": return "L"; case "r": return "R";
            case "start": return "Start"; case "select": return "Select";
            case "dpad_up": return L("Direcional ↑", "D-pad ↑");
            case "dpad_down": return L("Direcional ↓", "D-pad ↓");
            case "dpad_left": return L("Direcional ←", "D-pad ←");
            case "dpad_right": return L("Direcional →", "D-pad →");
            case "camera_reset": return L("Câmera atrás da Aya", "Camera behind Aya");
            default: return id;
        }
    }

    private static boolean controllerConnected() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d == null || d.isVirtual()) continue;
            int s = d.getSources();
            if ((s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) return true;
        }
        return false;
    }

    // ------------------------------------------------------------------------------ widgets

    private TextView text(String s, float sp, int color, boolean bold) {
        TextView t = new TextView(getContext());
        t.setText(s);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp * mHost.textScale());
        t.setTextColor(color);
        t.setTypeface(Typeface.create(bold ? "sans-serif-medium" : "sans-serif", Typeface.NORMAL));
        t.setIncludeFontPadding(true);
        return t;
    }

    private View line() {
        View v = new View(getContext());
        v.setBackgroundColor(C_LINE);
        return v;
    }

    GradientDrawable round(int fill, float radiusDp, int stroke) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusDp * mDp);
        if (stroke != 0) g.setStroke(Math.max(1, dp(1.5f)), stroke);
        return g;
    }

    private GradientDrawable tabBg(boolean selected, boolean cursor) {
        if (!selected) return round(0x00000000, 10, 0);
        return round(0xFF1C2026, 10, cursor ? C_ACCENT : 0);
    }

    private static int[] seq(int n) { int[] a = new int[n]; for (int i = 0; i < n; i++) a[i] = i; return a; }

    /** Pill switch drawn in the panel's colours. */
    class Switch extends View {
        private boolean on;
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF r = new RectF();
        Switch(Context c) { super(c); }
        void setOn(boolean v) { on = v; invalidate(); }
        @Override protected void onMeasure(int w, int h) { setMeasuredDimension(dp(46), dp(26)); }
        @Override protected void onDraw(Canvas c) {
            r.set(0, 0, getWidth(), getHeight());
            p.setColor(on ? C_ACCENT : 0xFF3A3F48);
            c.drawRoundRect(r, getHeight() / 2f, getHeight() / 2f, p);
            float rad = getHeight() / 2f - dp(3);
            float cx = on ? getWidth() - getHeight() / 2f : getHeight() / 2f;
            p.setColor(on ? 0xFFFFFFFF : 0xFFB8BEC6);
            c.drawCircle(cx, getHeight() / 2f, rad, p);
        }
    }

    interface IndexListener { void picked(int i); }

    /** Segmented control: one tap picks an option. */
    class Segmented extends LinearLayout {
        final List<TextView> opts = new ArrayList<>();
        IndexListener listener;
        Segmented(String[] labels) {
            super(SettingsPanel.this.getContext());
            setOrientation(HORIZONTAL);
            setBackground(round(C_CTRL, 9, 0));
            setPadding(dp(3), dp(3), dp(3), dp(3));
            for (int i = 0; i < labels.length; i++) {
                final int idx = i;
                TextView t = text(labels[i], 13.5f, C_SUB, true);
                t.setGravity(Gravity.CENTER);
                t.setSingleLine(true);
                t.setEllipsize(TextUtils.TruncateAt.END);
                t.setOnClickListener(v -> { if (listener != null) listener.picked(idx); });
                addView(t, new LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1));
                opts.add(t);
            }
        }
        void setSelected(int sel) {
            for (int i = 0; i < opts.size(); i++) {
                TextView t = opts.get(i);
                boolean on = i == sel;
                t.setTextColor(on ? C_ON_ACCENT : C_SUB);
                t.setBackground(on ? round(C_ACCENT, 7, 0) : null);
            }
        }
    }
}
