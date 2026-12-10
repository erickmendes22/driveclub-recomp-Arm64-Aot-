package org.driveclub.port;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PointF;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.Bundle;
import android.util.SparseArray;
import android.view.MotionEvent;
import android.view.View;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import java.util.ArrayList;
import java.util.List;

/** Racing touch controls; the full pad is available separately for the game's menus. */
public final class RacingControls extends View {
    public interface Listener { void onInput(State state); }
    public static final class State {
        public final int buttons;
        public final float lx, ly, rx, ry, l2, r2;
        public final boolean leftActive, rightActive;
        State(int buttons, float lx, float ly, float rx, float ry, float l2, float r2,
              boolean leftActive, boolean rightActive) {
            this.buttons=buttons; this.lx=lx; this.ly=ly; this.rx=rx; this.ry=ry;
            this.l2=l2; this.r2=r2; this.leftActive=leftActive; this.rightActive=rightActive;
        }
        public static State neutral() { return new State(0,0,0,0,0,0,0,false,false); }
    }
    private static final int LEFT=1, RIGHT=2, GAS=3, BRAKE=4, HANDBRAKE=5, CAMERA=6,
            PAUSE=7, MODE=8, UP=9, DOWN=10, DPAD_LEFT=11, DPAD_RIGHT=12,
            CROSS=13, CIRCLE=14, SQUARE=15, TRIANGLE=16, L1=17, R1=18, TOUCHPAD=19,
            TURN_LEFT=20, TURN_RIGHT=21, CENTER_TILT=22, RESET_TRACK=23;
    private static final int RED=0xffef3340, WHITE=0xfff4f6fa;
    private static final class Control {
        final int id, mask;
        final String description;
        final RectF bounds;
        final boolean round;
        Control(int id, int mask, String description, RectF bounds, boolean round) {
            this.id=id; this.mask=mask; this.description=description; this.bounds=bounds; this.round=round;
        }
    }
    private static final class Touch {
        final Control control;
        final float downX, downY;
        float x, y, pedal=1;
        Touch(Control control, float x, float y) {
            this.control=control; this.x=x; this.y=y; downX=x; downY=y;
        }
    }
    private final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path=new Path();
    private final ArrayList<Control> controls=new ArrayList<>();
    private final SparseArray<Touch> touches=new SparseArray<>();
    private final AccessibilityManager accessibility;
    private final Nodes nodes=new Nodes();
    private Listener listener;
    private State state=State.neutral();
    private boolean menu;
    private float unit=1, scale=1, steeringCurve=1.25f;

    static final float DEFAULT_WHEEL_X = .18f, DEFAULT_WHEEL_Y = .77f;
    private int drivingMethod = PlayOverlaySettings.WHEEL, wheelPosition;
    private PointF editedWheel;
    private boolean editingWheel;
    private int wheelPointer = -1;
    private float dragOffsetX, dragOffsetY;
    private Runnable recenter = () -> {};

    void setTiltRecenter(Runnable callback) { recenter = callback; }

    void configure(float scale, float opacity, float steeringCurve, int drivingMethod, int wheelPosition,
                   PointF wheelCenter) {
        editedWheel = wheelCenter;
        this.drivingMethod = drivingMethod;
        this.wheelPosition = wheelPosition;
        releaseAll();
        this.scale = scale;
        this.steeringCurve = steeringCurve;
        setAlpha(opacity);
        rebuild();
    }
    private int generation, accessibilityFocus=View.NO_ID, hover=View.NO_ID;

    public RacingControls(Context context) {
        super(context);
        setFocusable(true);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        setContentDescription(getContext().getString(R.string.touch_accessibility));
        accessibility=(AccessibilityManager)context.getSystemService(Context.ACCESSIBILITY_SERVICE);
    }
    public void setListener(Listener listener) { this.listener=listener; if (listener!=null) listener.onInput(state); }
    public State getState() { return state; }
    /** Actual reserved area for the upper Options/Menu buttons, in this View's coordinates. */
    public Rect getTopControlsBounds() {
        RectF bounds = new RectF();
        for (Control control : controls)
            if (control.id == PAUSE || control.id == MODE) bounds.union(control.bounds);
        Rect result = new Rect();
        bounds.roundOut(result);
        return result;
    }
    public boolean isMenuControlsVisible() { return menu; }
    public void setMenuControlsVisible(boolean visible) {
        if (menu==visible) return;
        menu=visible; releaseAll(); rebuild();
        sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_CONTENT_CHANGED);
        announceForAccessibility(menu ? getContext().getString(R.string.touch_menu) : getContext().getString(R.string.touch_race));
    }
    public void releaseAll() {
        wheelPointer = -1;
        ++generation; touches.clear(); state=State.neutral();
        if (getParent()!=null) getParent().requestDisallowInterceptTouchEvent(false);
        if (listener!=null) listener.onInput(state);
        invalidate();
    }
    void setEditingWheel(boolean editing) {
        editingWheel = editing;
        if (editing) menu = false;
        releaseAll();
        rebuild();
    }

    void resetWheelCenter() {
        editedWheel = new PointF(DEFAULT_WHEEL_X, DEFAULT_WHEEL_Y);
        rebuild();
    }

    PointF wheelCenter() {
        return editedWheel == null ? new PointF(DEFAULT_WHEEL_X, DEFAULT_WHEEL_Y - .07f * wheelPosition)
                : new PointF(editedWheel.x, editedWheel.y);
    }

    private boolean dragWheel(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            Control wheel = hit(event.getX(), event.getY());
            if (wheel == null || wheel.id != LEFT) return false;
            wheelPointer = event.getPointerId(0);
            dragOffsetX = wheel.bounds.centerX() - event.getX();
            dragOffsetY = wheel.bounds.centerY() - event.getY();
            return true;
        }
        if (wheelPointer == -1) return false;
        int index = event.findPointerIndex(wheelPointer);
        if (index >= 0 && (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_UP)) {
            float radius = 52 * unit;
            float x = clamp(event.getX(index) + dragOffsetX, radius + 10 * unit, getWidth() * .46f - radius);
            float y = clamp(event.getY(index) + dragOffsetY, radius + 53 * unit, getHeight() - radius - 10 * unit);
            editedWheel = new PointF(x / getWidth(), y / getHeight());
            rebuild();
        }
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL
                || (action == MotionEvent.ACTION_POINTER_UP && event.getPointerId(event.getActionIndex()) == wheelPointer))
            wheelPointer = -1;
        return true;
    }

    @Override protected void onSizeChanged(int w,int h,int oldw,int oldh) {
        releaseAll(); rebuild();
    }
    @Override protected void onDetachedFromWindow() { releaseAll(); super.onDetachedFromWindow(); }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused); if (!focused) releaseAll();
    }
    private void add(int id,int mask,String description,float x,float y,float w,float h,boolean round) {
        controls.add(new Control(id,mask,description,new RectF(x,y,x+w,y+h),round));
    }
    private void rebuild() {
        controls.clear(); accessibilityFocus=hover=View.NO_ID;
        float w=getWidth(),h=getHeight(); if (w<=0 || h<=0) return;
        unit=Math.min(scale*getResources().getDisplayMetrics().density,Math.min(w/640f,h/300f));
        float u=unit,m=10*u;
        // The hit targets are deliberately larger than the visible icons. A light
        // control on an edge must still be easy to find with a thumb while driving.
        add(MODE,0,
                menu?getContext().getString(R.string.touch_show_race):getContext().getString(R.string.touch_show_menu),w-m-48*u,m,48*u,48*u,false);
        add(PAUSE,0x8,getContext().getString(R.string.touch_pause),w-m-104*u,m,48*u,48*u,false);
        if (menu || editingWheel || drivingMethod == PlayOverlaySettings.WHEEL) {
            PointF center = wheelCenter();
            float radius = 52 * u;
            float x = clamp(center.x*w, m+radius, w*.46f-radius) - radius;
            float y = clamp(center.y*h, 53*u+radius, h-m-radius) - radius;
            add(LEFT,0,getContext().getString(R.string.touch_steer),
                    menu ? m : x,menu ? h-m-104*u : y,104*u,104*u,true);
        } else if (drivingMethod == PlayOverlaySettings.ARROWS) {
            add(TURN_LEFT,0,getContext().getString(R.string.touch_left),m+8*u,h-m-64*u,60*u,58*u,false);
            add(TURN_RIGHT,0,getContext().getString(R.string.touch_right),m+76*u,h-m-64*u,60*u,58*u,false);
        } else {
            add(CENTER_TILT,0,getContext().getString(R.string.touch_center),m+4*u,h-m-54*u,54*u,48*u,false);
        }
        if (!menu) {
            // Reserve the bottom of the game image for its speedometer. Only the
            // pedal itself is painted; there is no large panel behind these targets.
            add(GAS,0x200,getContext().getString(R.string.touch_gas),
                    w-m-68*u,h-m-116*u,68*u,104*u,false);
            add(BRAKE,0x100,getContext().getString(R.string.touch_brake),
                    w-m-128*u,h-m-91*u,52*u,79*u,false);
            float row=h-m-180*u;
            // Use the same left touchpad press as the desktop R key.
            add(RESET_TRACK,0x100000,getContext().getString(R.string.reset_track),
                    w-m-160*u,row-43*u,48*u,48*u,false);
            add(HANDBRAKE,0x2000,getContext().getString(R.string.touch_handbrake),
                    w-m-162*u,row+15*u,48*u,48*u,false);
            add(CAMERA,0x800,getContext().getString(R.string.touch_camera),
                    w-m-106*u,row,48*u,48*u,false);
            add(RIGHT,0,getContext().getString(R.string.touch_look),
                    w-m-48*u,row,48*u,48*u,false);
        } else {
            float x=m+198*u,y=h-m-112*u,s=42*u,g=4*u;
            add(UP,0x10,getContext().getString(R.string.touch_up),x,y-s-g,s,s,false);
            add(DOWN,0x40,getContext().getString(R.string.touch_down),x,y+s+g,s,s,false);
            add(DPAD_LEFT,0x80,getContext().getString(R.string.touch_dpad_left),x-s-g,y,s,s,false);
            add(DPAD_RIGHT,0x20,getContext().getString(R.string.touch_dpad_right),x+s+g,y,s,s,false);
            float cx=w-m-94*u,cy=h-m-100*u,r=27*u,d=60*u;
            add(CROSS,0x4000,getContext().getString(R.string.touch_confirm),cx-r,cy+d-r,2*r,2*r,true);
            add(CIRCLE,0x2000,getContext().getString(R.string.touch_back),cx+d-r,cy-r,2*r,2*r,true);
            add(SQUARE,0x8000,getContext().getString(R.string.touch_square),cx-d-r,cy-r,2*r,2*r,true);
            add(TRIANGLE,0x1000,getContext().getString(R.string.touch_triangle),cx-r,cy-d-r,2*r,2*r,true);
            add(L1,0x400,"L1",w/2-76*u,h-m-66*u,60*u,42*u,false);
            add(R1,0x800,"R1",w/2+16*u,h-m-66*u,60*u,42*u,false);
            add(TOUCHPAD,0x100000,getContext().getString(R.string.touch_touchpad),w/2-62*u,h-m-120*u,124*u,40*u,false);
        }
        invalidate();
    }
    private Control hit(float x,float y) {
        for (Control c:controls) {
            if (!c.bounds.contains(x,y)) continue;
            if (!c.round || Math.hypot(x-c.bounds.centerX(),y-c.bounds.centerY())<=c.bounds.width()/2) return c;
        }
        return null;
    }
    private boolean occupied(int control) {
        for(int i=0;i<touches.size();++i) if(touches.valueAt(i).control.id==control) return true;
        return false;
    }
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (editingWheel) return dragWheel(event);
        int action=event.getActionMasked(),index=event.getActionIndex();
        if (action==MotionEvent.ACTION_CANCEL) { releaseAll(); return true; }
        if (action==MotionEvent.ACTION_DOWN) {
            releaseAll();
            if (getParent()!=null) getParent().requestDisallowInterceptTouchEvent(true);
        }
        if (action==MotionEvent.ACTION_DOWN || action==MotionEvent.ACTION_POINTER_DOWN) {
            Control control=hit(event.getX(index),event.getY(index));
            if (control!=null && control.id==MODE) {
                setMenuControlsVisible(!menu); performClick(); return true;
            }
            if (control!=null && control.id==CENTER_TILT) { recenter.run(); performClick(); return true; }
            if (control!=null && !((control.id==LEFT || control.id==RIGHT) && occupied(control.id)))
                touches.put(event.getPointerId(index),new Touch(control,event.getX(index),event.getY(index)));
        } else if (action==MotionEvent.ACTION_UP || action==MotionEvent.ACTION_POINTER_UP) {
            touches.remove(event.getPointerId(index));
            if (action==MotionEvent.ACTION_UP && getParent()!=null) getParent().requestDisallowInterceptTouchEvent(false);
        }
        for(int i=0;i<event.getPointerCount();++i) {
            Touch t=touches.get(event.getPointerId(i)); if(t==null) continue;
            t.x=event.getX(i); t.y=event.getY(i);
            if(t.control.id==GAS || t.control.id==BRAKE)
                t.pedal=clamp(1-(t.y-t.downY)/t.control.bounds.height(),0,1);
        }
        publish(); return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    private static float clamp(float v,float lo,float hi) { return Math.max(lo,Math.min(hi,v)); }
    private static float steeringTravel(Control control) { return control.bounds.width()*.38f; }
    private float[] steering(Touch touch) {
        // Start straight wherever the thumb lands. Steering is one horizontal
        // axis, so moving the thumb up/down never weakens a held turn.
        float x=clamp((touch.x-touch.downX)/steeringTravel(touch.control),-1,1);
        float amount=Math.max(0,(Math.abs(x)-.04f)/.96f);
        return new float[]{Math.copySign((float)Math.pow(amount,steeringCurve),x),0};
    }
    private float[] stick(Touch t) {
        // Looking uses a small drag target instead of a permanently drawn second
        // joystick. Menus retain a conventional, absolute two-axis left stick.
        boolean look=t.control.id==RIGHT;
        float travel=look?34*unit:t.control.bounds.width()*.32f;
        float cx=look?t.downX:t.control.bounds.centerX();
        float cy=look?t.downY:t.control.bounds.centerY();
        float x=(t.x-cx)/travel,y=(t.y-cy)/travel;
        float length=(float)Math.hypot(x,y);
        if(length<.08f) return new float[]{0,0};
        float amount=(Math.min(length,1)-.08f)/.92f;
        return new float[]{x/length*amount,y/length*amount};
    }
    private void publish() {
        int buttons=0; float lx=0,ly=0,rx=0,ry=0,l2=0,r2=0; boolean left=false,right=false;
        for(int i=0;i<touches.size();++i) {
            Touch t=touches.valueAt(i); int id=t.control.id;
            if(id==LEFT || id==RIGHT) {
                float[] a=id==LEFT && !menu?steering(t):stick(t);
                if(id==LEFT) { lx=a[0];ly=a[1];left=true; } else { rx=a[0];ry=a[1];right=true; }
            } else if(id==GAS) { r2=Math.max(r2,t.pedal); if(t.pedal>.12f) buttons|=t.control.mask; }
            else if(id==BRAKE) { l2=Math.max(l2,t.pedal); if(t.pedal>.12f) buttons|=t.control.mask; }
            else buttons|=t.control.mask;
        }
        if (!menu && drivingMethod == PlayOverlaySettings.ARROWS) {
            boolean turnLeft = occupied(TURN_LEFT), turnRight = occupied(TURN_RIGHT);
            left = turnLeft || turnRight;
            lx = (turnRight ? 1f : 0f) - (turnLeft ? 1f : 0f);
        }
        state=new State(buttons,lx,ly,rx,ry,l2,r2,left,right);
        if(listener!=null) listener.onInput(state);
        invalidate();
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        for (Control control : controls) {
            boolean active = occupied(control.id);
            if (control.id == LEFT) {
                if (menu) drawStick(canvas, control, active);
                else drawWheel(canvas, control, active);
            } else if (control.id == GAS || control.id == BRAKE) {
                drawPedal(canvas, control, active);
            } else {
                RectF bounds = control.bounds;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(active ? 0xcc9f2938 : 0xae111720);
                if (control.round) canvas.drawOval(bounds, paint);
                else canvas.drawRoundRect(bounds, 10 * unit, 10 * unit, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth((active ? 2 : 1) * unit);
                paint.setColor(active ? RED : 0xaad9e0ec);
                if (control.round) canvas.drawOval(bounds, paint);
                else canvas.drawRoundRect(bounds, 10 * unit, 10 * unit, paint);
                drawIcon(canvas, control.id, bounds.centerX(), bounds.centerY());
            }
            drawFocus(canvas, control);
        }
    }

    private void drawFocus(Canvas canvas,Control control) {
        if(control.id!=accessibilityFocus) return;
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(2*unit);paint.setColor(WHITE);
        canvas.drawRoundRect(control.bounds,6*unit,6*unit,paint);
    }
    private void drawWheel(Canvas canvas,Control control,boolean active) {
        float u=unit,cx=control.bounds.centerX(),cy=control.bounds.centerY(),r=40*u;
        paint.setStyle(Paint.Style.FILL);paint.setColor(active?0x6820242d:0x30101720);
        canvas.drawCircle(cx,cy,r,paint);
        if (editingWheel) {
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(1.5f*u);
            paint.setColor(RED);
            canvas.drawCircle(cx,cy,r+9*u,paint);
        }
        canvas.save();canvas.rotate(state.lx*110,cx,cy);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStrokeWidth(4*u);paint.setColor(active?0xeef4f6fa:0xaaf4f6fa);
        canvas.drawCircle(cx,cy,r,paint);
        // Three spokes and a red centre marker make the control read as a wheel.
        canvas.drawLine(cx-r+3*u,cy-2*u,cx-10*u,cy+3*u,paint);
        canvas.drawLine(cx+r-3*u,cy-2*u,cx+10*u,cy+3*u,paint);
        canvas.drawLine(cx,cy+r-3*u,cx,cy+10*u,paint);
        paint.setStyle(Paint.Style.FILL);paint.setColor(active?0xd32c3541:0x9c202732);
        canvas.drawCircle(cx,cy,12*u,paint);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(u);paint.setColor(0x99ffffff);
        canvas.drawCircle(cx,cy,12*u,paint);
        paint.setStrokeWidth(4*u);paint.setColor(RED);
        canvas.drawLine(cx,cy-r-1*u,cx,cy-r+5*u,paint);
        paint.setStrokeCap(Paint.Cap.BUTT);canvas.restore();
    }
    private void drawPedal(Canvas canvas, Control control, boolean active) {
        boolean gas = control.id == GAS;
        RectF body = control.bounds;
        float u = unit;
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(gas ? 0xb3132226 : 0xbe541c2a);
        canvas.drawRoundRect(body, 14 * u, 14 * u, paint);
        float amount = gas ? state.r2 : state.l2;
        if (amount > 0) {
            canvas.save();
            canvas.clipRect(body.left, body.bottom - amount * body.height(), body.right, body.bottom);
            paint.setColor(gas ? 0xb375c09a : 0xd4e04155);
            canvas.drawRoundRect(body, 14 * u, 14 * u, paint);
            canvas.restore();
        }
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth((active ? 2 : 1.4f) * u);
        paint.setColor(gas ? 0xdde8f6ef : 0xf0ff929e);
        canvas.drawRoundRect(body, 14 * u, 14 * u, paint);
        drawIcon(canvas, control.id, body.centerX(), body.centerY());
    }

    private void drawIcon(Canvas canvas, int id, float x, float y) {
        float u = unit;
        paint.setStyle(Paint.Style.STROKE);
        paint.setColor(WHITE);
        paint.setStrokeWidth(2 * u);
        paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStrokeJoin(Paint.Join.ROUND);
        switch (id) {
            case PAUSE:
                paint.setStrokeWidth(3.5f * u);
                canvas.drawLine(x-5*u,y-8*u,x-5*u,y+8*u,paint);
                canvas.drawLine(x+5*u,y-8*u,x+5*u,y+8*u,paint);
                break;
            case MODE:
                if (menu) {
                    canvas.drawCircle(x,y,10*u,paint);
                    canvas.drawLine(x-9*u,y,x+9*u,y,paint);
                    canvas.drawLine(x,y,x,y+9*u,paint);
                } else {
                    canvas.drawRoundRect(x-13*u,y-8*u,x+13*u,y+8*u,5*u,5*u,paint);
                    canvas.drawLine(x-9*u,y,x-3*u,y,paint);
                    canvas.drawLine(x-6*u,y-3*u,x-6*u,y+3*u,paint);
                    canvas.drawPoint(x+4*u,y+2*u,paint);
                    canvas.drawPoint(x+8*u,y-2*u,paint);
                }
                break;
            case GAS:
                paint.setStrokeWidth(2.8f*u);
                chevron(canvas,x,y-5*u,0,9*u);
                chevron(canvas,x,y+5*u,0,9*u);
                break;
            case BRAKE:
                paint.setStrokeWidth(2.8f*u);
                canvas.drawCircle(x,y,10*u,paint);
                canvas.drawLine(x-4*u,y,x+4*u,y,paint);
                break;
            case CAMERA:
                canvas.drawRoundRect(x-11*u,y-6*u,x+11*u,y+9*u,2*u,2*u,paint);
                canvas.drawLine(x-5*u,y-9*u,x+4*u,y-9*u,paint);
                canvas.drawCircle(x,y+u,4*u,paint);
                break;
            case HANDBRAKE:
                canvas.drawArc(x-13*u,y-11*u,x+13*u,y+11*u,-55,110,false,paint);
                canvas.drawArc(x-13*u,y-11*u,x+13*u,y+11*u,125,110,false,paint);
                canvas.drawCircle(x,y,8*u,paint);
                // Parking-brake P, not an ambiguous warning/exclamation mark.
                label(canvas,"P",x,y+4*u,12,WHITE,true);
                break;
            case RESET_TRACK:
                // A turn back down onto a marked lane.
                path.reset();
                path.moveTo(x+10*u,y-2*u);
                path.cubicTo(x+10*u,y-15*u,x-7*u,y-15*u,x-7*u,y-2*u);
                path.moveTo(x-12*u,y-6*u);
                path.lineTo(x-7*u,y-u);
                path.lineTo(x-2*u,y-6*u);
                path.moveTo(x-5*u,y+4*u);
                path.lineTo(x-9*u,y+12*u);
                path.moveTo(x+5*u,y+4*u);
                path.lineTo(x+9*u,y+12*u);
                path.moveTo(x,y+6*u);
                path.lineTo(x,y+8*u);
                path.moveTo(x,y+11*u);
                path.lineTo(x,y+12*u);
                canvas.drawPath(path,paint);
                break;
            case RIGHT:
                path.reset();
                path.moveTo(x-12*u,y);path.quadTo(x,y-13*u,x+12*u,y);
                path.quadTo(x,y+13*u,x-12*u,y);path.close();
                canvas.drawPath(path,paint);
                canvas.drawCircle(x+state.rx*2*u,y+state.ry*2*u,3*u,paint);
                break;
            case CENTER_TILT:
                canvas.drawCircle(x,y,8*u,paint);
                canvas.drawLine(x-12*u,y,x-5*u,y,paint);
                canvas.drawLine(x+5*u,y,x+12*u,y,paint);
                canvas.drawLine(x,y-12*u,x,y-5*u,paint);
                canvas.drawLine(x,y+5*u,x,y+12*u,paint);
                canvas.drawPoint(x,y,paint);
                break;
            case UP: chevron(canvas,x,y,0,7*u); break;
            case DOWN: chevron(canvas,x,y,180,7*u); break;
            case TURN_LEFT:
            case DPAD_LEFT: chevron(canvas,x,y,270,8*u); break;
            case TURN_RIGHT:
            case DPAD_RIGHT: chevron(canvas,x,y,90,8*u); break;
            case CROSS:
                paint.setColor(0xffb5d0ff);
                canvas.drawLine(x-7*u,y-7*u,x+7*u,y+7*u,paint);
                canvas.drawLine(x+7*u,y-7*u,x-7*u,y+7*u,paint);
                break;
            case CIRCLE:
                paint.setColor(0xffffb1bb);
                canvas.drawCircle(x,y,9*u,paint);
                break;
            case SQUARE:
                paint.setColor(0xffeec7e8);
                canvas.drawRect(x-8*u,y-8*u,x+8*u,y+8*u,paint);
                break;
            case TRIANGLE:
                paint.setColor(0xffa1e0c7);
                path.reset();path.moveTo(x,y-10*u);
                path.lineTo(x+10*u,y+8*u);path.lineTo(x-10*u,y+8*u);path.close();
                canvas.drawPath(path,paint);
                break;
            case TOUCHPAD:
                canvas.drawRoundRect(x-14*u,y-8*u,x+14*u,y+8*u,2*u,2*u,paint);
                canvas.drawLine(x-7*u,y+4*u,x+7*u,y+4*u,paint);
                break;
            case L1:
            case R1:
                label(canvas,id==L1 ? "L1" : "R1",x,y+6*u,17,WHITE,true);
                break;
            default:
                break;
        }
        paint.setStrokeCap(Paint.Cap.BUTT);
        paint.setStrokeJoin(Paint.Join.MITER);
    }

    private void chevron(Canvas canvas, float x, float y, int angle, float size) {
        canvas.save();
        canvas.rotate(angle,x,y);
        path.reset();path.moveTo(x-size,y+size/2);
        path.lineTo(x,y-size/2);path.lineTo(x+size,y+size/2);
        canvas.drawPath(path,paint);
        canvas.restore();
    }

    private void drawStick(Canvas canvas,Control c,boolean active) {
        float cx=c.bounds.centerX(),cy=c.bounds.centerY(),radius=c.bounds.width()/2;
        paint.setStyle(Paint.Style.FILL);paint.setColor(0x68121720);canvas.drawCircle(cx,cy,radius,paint);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(unit);paint.setColor(active?RED:0x99ffffff);
        canvas.drawCircle(cx,cy,radius,paint);
        paint.setColor(0x44ffffff);canvas.drawCircle(cx,cy,radius*.66f,paint);
        canvas.drawLine(cx-radius*.32f,cy,cx+radius*.32f,cy,paint);
        canvas.drawLine(cx,cy-radius*.32f,cx,cy+radius*.32f,paint);
        float x=c.id==LEFT?state.lx:state.rx,y=c.id==LEFT?state.ly:state.ry;
        paint.setStyle(Paint.Style.FILL);paint.setColor(active?0xddf04450:0xaaaab2c0);
        canvas.drawCircle(cx+x*radius*.64f,cy+y*radius*.64f,radius*.32f,paint);
    }
    private void label(Canvas canvas,String text,float x,float y,float size,int color,boolean bold) {
        paint.setStyle(Paint.Style.FILL);paint.setColor(color);paint.setTextSize(size*unit);
        paint.setTypeface(bold?Typeface.create("sans-serif-medium",Typeface.NORMAL):Typeface.DEFAULT);
        paint.setTextAlign(Paint.Align.CENTER);canvas.drawText(text,x,y,paint);
    }

    @Override public AccessibilityNodeProvider getAccessibilityNodeProvider() { return nodes; }
    private void event(int id,int type) {
        if(accessibility==null || !accessibility.isEnabled() || getParent()==null) return;
        AccessibilityEvent event=AccessibilityEvent.obtain(type);
        event.setPackageName(getContext().getPackageName());event.setSource(this,id);
        getParent().requestSendAccessibilityEvent(this,event);
    }
    @Override public boolean dispatchHoverEvent(MotionEvent e) {
        if(accessibility!=null && accessibility.isTouchExplorationEnabled()) {
            Control c=e.getActionMasked()==MotionEvent.ACTION_HOVER_EXIT?null:hit(e.getX(),e.getY());
            int next=c==null?View.NO_ID:c.id;
            if(next!=hover) { if(hover!=View.NO_ID) event(hover,AccessibilityEvent.TYPE_VIEW_HOVER_EXIT);
                hover=next;if(hover!=View.NO_ID) event(hover,AccessibilityEvent.TYPE_VIEW_HOVER_ENTER); }
            return next!=View.NO_ID;
        }
        return super.dispatchHoverEvent(e);
    }
    private final class Nodes extends AccessibilityNodeProvider {
        @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
            if(id==HOST_VIEW_ID) {
                AccessibilityNodeInfo node=AccessibilityNodeInfo.obtain(RacingControls.this);
                onInitializeAccessibilityNodeInfo(node);
                for(Control c:controls) node.addChild(RacingControls.this,c.id);
                return node;
            }
            Control c=null;for(Control item:controls) if(item.id==id) c=item;
            if(c==null) return null;
            AccessibilityNodeInfo node=AccessibilityNodeInfo.obtain();
            node.setSource(RacingControls.this,id);node.setParent(RacingControls.this);
            node.setPackageName(getContext().getPackageName());node.setClassName("android.widget.Button");
            node.setContentDescription(c.description);node.setEnabled(true);node.setVisibleToUser(isShown());
            node.setFocusable(true);node.setClickable(true);node.setAccessibilityFocused(accessibilityFocus==id);
            Rect bounds=new Rect();c.bounds.roundOut(bounds);node.setBoundsInParent(bounds);
            int[] screen=new int[2];getLocationOnScreen(screen);bounds.offset(screen[0],screen[1]);node.setBoundsInScreen(bounds);
            node.addAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_CLICK);
            node.addAction(accessibilityFocus==id?AccessibilityNodeInfo.AccessibilityAction.ACTION_CLEAR_ACCESSIBILITY_FOCUS:
                    AccessibilityNodeInfo.AccessibilityAction.ACTION_ACCESSIBILITY_FOCUS);
            if(id==LEFT || id==RIGHT) {
                node.setClassName("android.widget.SeekBar");
                node.setRangeInfo(AccessibilityNodeInfo.RangeInfo.obtain(AccessibilityNodeInfo.RangeInfo.RANGE_TYPE_FLOAT,-1,1,id==LEFT?state.lx:state.rx));
                node.addAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_SET_PROGRESS);
            }
            return node;
        }
        @Override public List<AccessibilityNodeInfo> findAccessibilityNodeInfosByText(String text,int id) {
            ArrayList<AccessibilityNodeInfo> found=new ArrayList<>();
            for(Control c:controls) if(c.description.toLowerCase(java.util.Locale.ROOT).contains(text.toLowerCase(java.util.Locale.ROOT)))
                found.add(createAccessibilityNodeInfo(c.id));
            return found;
        }
        @Override public boolean performAction(int id,int action,Bundle args) {
            Control c=null;for(Control item:controls) if(item.id==id) c=item;if(c==null) return false;
            if(action==AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS) {
                accessibilityFocus=id;event(id,AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED);invalidate();return true;
            }
            if(action==AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS) {
                accessibilityFocus=View.NO_ID;event(id,AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED);invalidate();return true;
            }
            if(action==AccessibilityNodeInfo.ACTION_CLICK || action==AccessibilityNodeInfo.AccessibilityAction.ACTION_SET_PROGRESS.getId()) {
                if(id==MODE) { setMenuControlsVisible(!menu);return true; }
                if(id==CENTER_TILT) { recenter.run();event(id,AccessibilityEvent.TYPE_VIEW_CLICKED);return true; }
                float x=c.bounds.centerX(),y=c.bounds.centerY();
                int pointer=-1000-id,epoch=generation;
                Touch touch=new Touch(c,x,y);
                if(args!=null && (id==LEFT || id==RIGHT)) {
                    float value=clamp(args.getFloat(AccessibilityNodeInfo.ACTION_ARGUMENT_PROGRESS_VALUE),-1,1);
                    if(id==LEFT && !menu) {
                        float offset=value==0?0:.04f+.96f*(float)Math.pow(Math.abs(value),1/steeringCurve);
                        touch.x+=Math.copySign(offset,value)*steeringTravel(c);
                    } else {
                        float travel=id==RIGHT?34*unit:c.bounds.width()*.32f;
                        touch.x+=Math.copySign(value==0?0:.08f+.92f*Math.abs(value),value)*travel;
                    }
                }
                touches.put(pointer,touch);publish();event(id,AccessibilityEvent.TYPE_VIEW_CLICKED);
                postDelayed(()->{ if(generation==epoch) { touches.remove(pointer);publish(); } },150);
                return true;
            }
            return false;
        }
    }
}
