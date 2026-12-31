// RimWorld on the Switch: this does the job Steam Input has on a Steam Deck. Controller and touch screen become the mouse and the
// keys the game understands, after Ludeon's own Steam Deck layout, which is read from the player's copy of the game.
// The runtime loads this before the game (property STARTUP_HOOKS). The pad comes from runtime/src/nx_pad.c.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using RimWorld.Planet;
using UnityEngine;
using UnityStubs.Gui;
using UnityStubs.Internal;
using Verse;
using Waylith;
using Waylith.Windowing;

internal static class StartupHook
{
    public static void Initialize()
    {
        if (!NxPad.Connect()) return;
        new Thread(() =>
        {
            while (!Array.Exists(AppDomain.CurrentDomain.GetAssemblies(), a => a.GetName().Name == "Assembly-CSharp")) Thread.Sleep(50);
            while (!NxInput.Attach()) Thread.Sleep(50);
        }) { IsBackground = true, Name = "nx input" }.Start();
    }
}

internal static unsafe class NxPad
{
    [StructLayout(LayoutKind.Sequential)]
    public struct State
    {
        public ulong Buttons;
        public float LX, LY, RX, RY;
        public uint Flags, Touches;
        public uint Id0; public float X0, Y0;
        public uint Id1; public float X1, Y1;
    }

    [DllImport("libc.so.6", EntryPoint = "syscall")] private static extern nint Syscall(nint number, byte* name);
    private static delegate* unmanaged<State*, int> _read;
    private static delegate* unmanaged<byte*, byte*, nuint, int> _keyboard;

    private static nint Host(string name) { fixed (byte* p = Encoding.ASCII.GetBytes(name + "\0")) { nint f = Syscall(0x4c58, p); return f == -1 ? 0 : f; } }
    public static bool Connect()
    {
        _read = (delegate* unmanaged<State*, int>)Host("nx_pad");
        _keyboard = (delegate* unmanaged<byte*, byte*, nuint, int>)Host("nx_keyboard");
#if NX_TEST
        return true;
#else
        return _read != null && _keyboard != null;
#endif
    }
#if NX_TEST   // the pad comes from a file: "SECONDS BUTTONS(hex) LX LY RX RY [X Y [X Y]]" a line, valid until the next one; it starts when the game has loaded
    private static readonly string[] Script = File.ReadAllLines(Environment.GetEnvironmentVariable("NX_PAD_SCRIPT"));
    private static readonly Stopwatch Clock = new Stopwatch();
    public static State Read()
    {
        State s = default;
        if (!Clock.IsRunning)
        {
            if (!PlayDataLoader.Loaded || LongEventHandler.AnyEventNowOrWaiting) return s;
            Console.WriteLine("nx test: the game has loaded");
            Clock.Start();
        }
        foreach (string line in Script)
        {
            string[] w = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            if (w.Length < 6 || w[0][0] == '#') continue;
            float F(int i) => i < w.Length ? float.Parse(w[i], System.Globalization.CultureInfo.InvariantCulture) : 0;
            if (Clock.Elapsed.TotalSeconds < F(0)) break;
            if (w[1] == "end") { Console.WriteLine("nx test: end"); Environment.Exit(0); }
            s = new State { Buttons = Convert.ToUInt64(w[1], 16), LX = F(2), LY = F(3), RX = F(4), RY = F(5), Touches = (uint)(w.Length - 6) / 2, X0 = F(6), Y0 = F(7), X1 = F(8), Y1 = F(9), Flags = 4 };
        }
        return s;
    }
    private static string _seen;
    public static void Report(string what) { if (what != _seen) Console.WriteLine($"nx test {Clock.Elapsed.TotalSeconds:0.00} {_seen = what}"); }
#else
    public static State Read() { State s = default; _read(&s); return s; }
#endif
    public static string Keyboard(string initial)   // null if it was cancelled
    {
        byte[] result = new byte[4096];
        fixed (byte* i = Encoding.UTF8.GetBytes((initial ?? "") + "\0"), r = result) { int n = _keyboard(i, r, (nuint)result.Length); return n < 0 ? null : Encoding.UTF8.GetString(result, 0, n); }
    }
}

internal sealed class Binding
{
    public string Kind = "", Value = "";
    public PhysicalKey Key;
    public PointerButton Button;
    public bool Repeat, Down;
    public double Next;
    public bool TypesText => Value.Length == 1 || Value == "SPACE";

    private static readonly Dictionary<string, PhysicalKey> Keys = new Dictionary<string, PhysicalKey>
    {
        ["RETURN"] = PhysicalKey.Enter, ["ESCAPE"] = PhysicalKey.Escape, ["TAB"] = PhysicalKey.Tab, ["SPACE"] = PhysicalKey.Space, ["HOME"] = PhysicalKey.Home, ["END"] = PhysicalKey.End,
        ["PAGE_UP"] = PhysicalKey.PageUp, ["PAGE_DOWN"] = PhysicalKey.PageDown, ["LEFT_SHIFT"] = PhysicalKey.ShiftLeft, ["LEFT_CONTROL"] = PhysicalKey.ControlLeft, ["LEFT_ALT"] = PhysicalKey.AltLeft,
    };
    public static Binding Parse(string text, bool repeat)   // "key_press RETURN, Accept"
    {
        string[] w = text.Split(',')[0].Trim().Split(' ');
        if (w.Length < 2) return null;
        var b = new Binding { Kind = w[0], Value = w[1], Repeat = repeat };
        switch (b.Kind)
        {
            case "key_press": return Keys.TryGetValue(b.Value, out b.Key) || Enum.TryParse((b.Value.Length > 1 ? "" : char.IsDigit(b.Value[0]) ? "Digit" : "Key") + b.Value, true, out b.Key) ? b : null;
            case "mouse_button": return Enum.TryParse(b.Value, true, out b.Button) ? b : null;
            case "mouse_wheel": return b;
            default: return null;
        }
    }
}

internal static class Layout
{
    private sealed class Node : List<(string Name, object Value)>
    {
        public Node Child(string name) => Find(e => e.Name == name).Value as Node ?? new Node();
        public string Text(string name) => Find(e => e.Name == name).Value as string ?? "";
    }

    public static Dictionary<string, Binding> Load(string path)   // "place/input" -> what it does
    {
        MatchCollection tokens = Regex.Matches(File.ReadAllText(path), "\"((?:[^\"\\\\]|\\\\.)*)\"|([{}])");
        int at = 0;
        Node Block()
        {
            var n = new Node();
            while (at < tokens.Count)
            {
                Match name = tokens[at++];
                if (name.Value == "}") break;
                Match value = tokens[at++];
                n.Add((name.Groups[1].Value, value.Value == "{" ? Block() : value.Groups[1].Value));
            }
            return n;
        }
        Node root = Block().Child("controller_mappings");
        var result = new Dictionary<string, Binding>();
        foreach (var (id, use) in root.Child("preset").Child("group_source_bindings"))
        {
            string[] where = ((string)use).Split(' ');   // "button_diamond active"
            if (where.Length != 2 || where[1] != "active") continue;
            Node group = root.Find(e => e.Name == "group" && ((Node)e.Value).Text("id") == id).Value as Node;
            if (group == null) continue;
            foreach (var (input, body) in group.Child("inputs"))
            {
                Node press = ((Node)body).Child("activators").Child("Full_Press");
                Binding b = Binding.Parse(press.Child("bindings").Text("binding"), press.Child("settings").Text("hold_repeats") == "1");
                if (b != null) result[where[0] + "/" + input] = b;
            }
        }
        return result;
    }
}

internal static class NxInput
{
    // Bits of HidNpadButton and their place in the layout. The Switch has no buttons on the back: theirs are on the D-pad and on the
    // click of the left stick, which only repeat other buttons in Ludeon's layout.
    private static readonly (int Bit, string Place)[] Places =
    {
        (0, "button_diamond/button_a"), (1, "button_diamond/button_b"), (2, "button_diamond/button_x"), (3, "button_diamond/button_y"),
        (6, "switch/left_bumper"), (7, "switch/right_bumper"), (8, "left_trigger/edge"), (9, "right_trigger/edge"), (10, "switch/button_escape"), (11, "switch/button_menu"),
        (16, "joystick/dpad_west"), (17, "joystick/dpad_north"), (18, "joystick/dpad_east"), (19, "joystick/dpad_south"), (5, "right_joystick/click"),
        (4, "switch/button_back_right"), (12, "switch/button_back_left_upper"), (14, "switch/button_back_right_upper"), (15, "switch/button_back_left"),
    };
    private const double TapTime = 0.45, TapRange = 14;

    private static readonly List<(ulong Mask, Binding Binding)> _buttons = new List<(ulong, Binding)>();
    private static readonly Queue<Action> _steps = new Queue<Action>();   // one a frame, so that the game sees each
    private static IInputInjector _input;
    private static IWindow _window;
    private static double _x, _y, _now;
    private static bool _placed, _ending;

    public static bool ShowPointer { get; private set; }
    public static Vector2 PointerPosition => new Vector2((float)(_x * _window.ScaleFactor), (float)(_y * _window.ScaleFactor));

    public static bool Attach()
    {
        EngineApplication app = EngineApplication.Instance;
        if (app?.WindowSystem == null) return false;
        Dictionary<string, Binding> layout = Layout.Load(Path.Combine(AppContext.BaseDirectory, "SteamInputDefaultConfiguration_SteamDeck.vdf"));
        foreach (var (bit, place) in Places) if (layout.TryGetValue(place, out Binding b)) _buttons.Add((1ul << bit, b));
        _buttons.Add((1ul << 13, Binding.Parse("key_press E, Rotate", false)));
        Console.WriteLine($"nx input: {_buttons.Count} buttons, {layout.Count} bindings in the game's Steam Deck layout");
        try { ReadSettings(); } catch (Exception e) { Console.WriteLine("nx input: NxControls.txt: " + e.Message); }
        app.PrePollEvents += Frame;
        return true;
    }

    // with NX_STATUS=SECONDS in the environment: a line now and then about how the game does
    private static readonly double StatusEvery = double.TryParse(Environment.GetEnvironmentVariable("NX_STATUS"), out double every) ? every : 0;
    private static readonly Stopwatch StatusClock = Stopwatch.StartNew();
    private static int _frames;
    private static void Status()
    {
        _frames++;
        double t = StatusClock.Elapsed.TotalSeconds;
        if (StatusEvery <= 0 || t < StatusEvery) return;
        Game game = Current.Game;
        Console.WriteLine($"nx status: {_frames / t:0.0} frames a second, {Current.ProgramState}{(LongEventHandler.AnyEventNowOrWaiting ? ", busy" : "")}" +
            (game?.tickManager == null ? "" : $", tick {game.tickManager.TicksGame}, {game.Maps?.Count} maps") + $", {GC.GetTotalMemory(false) >> 20} MiB of objects");
        _frames = 0;
        StatusClock.Restart();
    }

    private static void Frame(EngineApplication app)
    {
        Status();
        NxPad.State s = NxPad.Read();
        if ((s.Flags & 1) != 0)
        {
            if (!_ending) app.RequestShutdown("closed from the HOME Menu");
            _ending = true;
            return;
        }
        _window = app.Window;
        if (_window == null || _window.IsDisposed) return;
        _input = app.WindowSystem.InputInjector;
#if NX_TEST
        if (!_window.IsVisible) _window.Show();   // -Headless never does, and only a visible window gets the focus
#endif
        if (!_window.IsFocused) _input.SetFocused(_window, true);   // keys need it, and the engine idles without
        DebugSettings.simulateUsingSteamDeck = true;   // the game's own switch for its Steam Deck interface
        double before = _now;
        _now = Stopwatch.GetTimestamp() / (double)Stopwatch.Frequency;
        if (!_placed) { _placed = true; _x = _window.Size.Width / 2; _y = _window.Size.Height / 2; }
        if (_steps.Count > 0) _steps.Dequeue()();
        TextField();
        foreach (var (mask, b) in _buttons) Set(b, (s.Buttons & mask) != 0);
        Stick(s.RX, s.RY, (float)Math.Min(_now - before, 0.05));
        Touch(s);
        NxPointer.Ensure();
#if NX_TEST
        string keys = "";
        foreach (KeyCode k in new[] { KeyCode.W, KeyCode.A, KeyCode.S, KeyCode.D, KeyCode.Return, KeyCode.Escape, KeyCode.Tab, KeyCode.Space, KeyCode.LeftShift, KeyCode.Home, KeyCode.End, KeyCode.E }) if (Input.GetKey(k)) keys += " " + k;
        for (int i = 0; i < 3; i++) if (Input.GetMouseButton(i)) keys += " mouse" + i;
        NxPad.Report($"mouse {Input.mousePosition.x:0},{Input.mousePosition.y:0} wheel {Input.mouseScrollDelta.y:0} deck {Verse.Steam.SteamDeck.IsSteamDeck} focus {_window.IsFocused} held{keys}");
#endif
    }

    private static void Set(Binding b, bool down)
    {
        if (down && b.Down && b.Repeat && _now >= b.Next) { b.Next = _now + 0.08; Wheel(b); }
        if (b.Down == down) return;
        if (down && b.Kind == "key_press" && b.TypesText && _window.TextInput.IsActive) return;
        b.Down = down;
        if (b.Kind == "key_press") { if (down) _input.KeyDown(b.Key); else _input.KeyUp(b.Key); }
        else if (b.Kind == "mouse_button") { if (down) _input.PressButton(_window, b.Button); else _input.ReleaseButton(_window, b.Button); }
        else if (down) { b.Next = _now + 0.3; Wheel(b); }
    }
    private static void Wheel(Binding b) => _input.Scroll(_window, ScrollDelta.Lines(0, b.Value == "SCROLL_UP" ? 1 : -1));

    private static void MoveTo(double x, double y)
    {
        _x = Math.Clamp(x, 0, _window.Size.Width - 1);
        _y = Math.Clamp(y, 0, _window.Size.Height - 1);
        _input.MovePointer(_window, new LogicalPosition(_x, _y));
    }
    // The right stick as the mouse: exact near the middle, quick at the edge, and quicker still while it is held there. Over things that
    // can be clicked it brakes. The numbers can be changed in saves/Config/NxControls.txt, lines "name value".
    private static float _speed = 620, _boost = 2.6f, _boostTime = 0.45f, _curve = 2, _deadZone = 0.10f, _brake = 0.5f;   // speed: pixels a second on a screen 1280 wide
    private static float _held, _dirX, _dirY;
    private static double _farAt;
    private static void ReadSettings()
    {
        string path = Path.Combine(GenFilePaths.ConfigFolderPath, "NxControls.txt");
        if (!File.Exists(path)) return;
        foreach (string line in File.ReadAllLines(path))
        {
            string[] w = line.Split((char[])null, StringSplitOptions.RemoveEmptyEntries);
            if (w.Length < 2 || !float.TryParse(w[1], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out float v)) continue;
            switch (w[0].ToLowerInvariant())
            {
                case "speed": _speed = Mathf.Clamp(v, 50, 5000); break;
                case "boost": _boost = Mathf.Clamp(v, 1, 10); break;
                case "boosttime": _boostTime = Mathf.Clamp(v, 0.05f, 5); break;
                case "curve": _curve = Mathf.Clamp(v, 0.5f, 5); break;
                case "deadzone": _deadZone = Mathf.Clamp(v, 0, 0.6f); break;
                case "brake": _brake = Mathf.Clamp(v, 0.1f, 1); break;
            }
        }
        Console.WriteLine($"nx input: speed {_speed}, boost {_boost} after {_boostTime} s, curve {_curve}, dead zone {_deadZone}, brake {_brake}");
    }
    private static readonly FieldInfo Hovered = typeof(Verse.Sound.MouseoverSounds).GetField("lastUsedCallInd", BindingFlags.NonPublic | BindingFlags.Static);   // the button under the mouse, -1 = none
    private static bool OverTarget()
    {
        if (Hovered?.GetValue(null) is int i && i >= 0) return true;
        if (!OnMap) return false;
        IntVec3 cell = UI.MouseCell();
        if (!cell.InBounds(Find.CurrentMap)) return false;
        foreach (Thing t in Find.CurrentMap.thingGrid.ThingsListAtFast(cell)) if (t is Pawn || t.def.category == ThingCategory.Item) return true;
        return false;
    }
    private static void Stick(float x, float y, float dt)
    {
        float m = MathF.Sqrt(x * x + y * y);
        if (m < _deadZone) { _held = 0; return; }
        x /= m; y /= m;
        float along = x * _dirX + y * _dirY;
        if (m < 0.5f && along < 0 && _now - _farAt < 0.12) return;   // a stick that is let go swings past the middle
        if (m > 0.5f) { _farAt = _now; _dirX = x; _dirY = y; }
        float t = Math.Min(1, (m - _deadZone) / (0.95f - _deadZone));   // few sticks reach 1 in every direction
        _held = t > 0.9f && along > 0.7f ? Math.Min(1, _held + dt / _boostTime) : 0;
        float speed = MathF.Pow(t, _curve) * _speed * (1 + (_boost - 1) * _held * _held * (3 - 2 * _held));
        if (t < 0.85f && OverTarget()) speed *= _brake;
        speed *= dt * (float)_window.Size.Width / 1280;
        ShowPointer = true;
        MoveTo(_x + x * speed, _y - y * speed);
    }

    // One finger is the mouse: tap = click, drag = drag, hold = right click. Two fingers move the map and zoom; elsewhere they are
    // a drag with the middle button, and their distance is the wheel.
    private enum Finger { None, Waiting, Dragging, Done, Two, Map }
    private static Finger _finger;
    private static double _x0, _y0, _t0, _spread;
    private static bool OnMap => Current.ProgramState == ProgramState.Playing && Find.CurrentMap != null && !WorldRendererUtility.WorldSelected && Find.WindowStack.GetWindowAt(UI.MousePositionOnUIInverted) == null;
    private static void Touch(in NxPad.State s)
    {
        double w = _window.Size.Width, h = _window.Size.Height, x = s.X0 * w, y = s.Y0 * h;
        if (s.Touches == 0)
        {
            if (_finger == Finger.Waiting) Click(PointerButton.Left);
            else if (_finger == Finger.Dragging) _input.ReleaseButton(_window, PointerButton.Left);
            else if (_finger == Finger.Two) _input.ReleaseButton(_window, PointerButton.Middle);
            _finger = Finger.None;
            return;
        }
        ShowPointer = false;
        if (s.Touches == 2)
        {
            double cx = (s.X0 + s.X1) / 2 * w, cy = (s.Y0 + s.Y1) / 2 * h, d = Math.Sqrt(Math.Pow((s.X0 - s.X1) * w, 2) + Math.Pow((s.Y0 - s.Y1) * h, 2));
            if (_finger != Finger.Two && _finger != Finger.Map)
            {
                if (_finger == Finger.Dragging) _input.ReleaseButton(_window, PointerButton.Left);
                MoveTo(cx, cy);
                _finger = OnMap ? Finger.Map : Finger.Two;
                if (_finger == Finger.Two) _input.PressButton(_window, PointerButton.Middle);
                _spread = d; _x0 = cx; _y0 = cy;
                return;
            }
            if (_finger == Finger.Map)
            {
                CameraDriver camera = Find.CameraDriver;
                if (camera == null || Find.CurrentMap == null) return;
                Vector3 at = Find.Camera.transform.position;
                double cells = camera.RootSize * 2 / h;   // per pixel
                at.x -= (float)((cx - _x0) * cells); at.z += (float)((cy - _y0) * cells);
                camera.SetRootPosAndSize(at, Mathf.Clamp((float)(camera.RootSize * _spread / Math.Max(d, 1)), camera.config.sizeRange.min, camera.config.sizeRange.max));
                _spread = d; _x0 = cx; _y0 = cy;
                return;
            }
            MoveTo(cx, cy);
            if (d > _spread * 1.12) { _input.Scroll(_window, ScrollDelta.Lines(0, 1)); _spread = d; }
            else if (d < _spread / 1.12) { _input.Scroll(_window, ScrollDelta.Lines(0, -1)); _spread = d; }
            return;
        }
        switch (_finger)
        {
            case Finger.None:
                _finger = Finger.Waiting; _x0 = x; _y0 = y; _t0 = _now;
                MoveTo(x, y);
                break;
            case Finger.Waiting:
                if (Math.Abs(x - _x0) + Math.Abs(y - _y0) > TapRange) { _input.PressButton(_window, PointerButton.Left); _finger = Finger.Dragging; }
                else if (_now - _t0 > TapTime) { Click(PointerButton.Right); _finger = Finger.Done; }
                break;
            case Finger.Dragging:
                MoveTo(x, y);
                break;
        }
    }
    private static void Click(PointerButton button)
    {
        _input.PressButton(_window, button);
        _steps.Enqueue(() => _input.ReleaseButton(_window, button));
    }

    // The software keyboard comes up when a text field gets the focus, by the same rule the game has for the Steam Deck
    private static int _field, _clicks;
    private static void TextField()
    {
        int id = GUIUtility.keyboardControl;
        if (id == 0 || Prefs.SteamDeckKeyboardMode || !(GUIUtility.QueryStateObject(typeof(TextEditor), id) is TextEditor ed) || TextFocus.IsReadOnly(ed)) { _field = 0; return; }
        if ((ed.controlID == _field && TextFocus.FocusClickCount == _clicks) || ed.position == default(Rect) || _window.PressedButtons != PointerButtons.None) return;
        _field = ed.controlID; _clicks = TextFocus.FocusClickCount;
        string text = NxPad.Keyboard(ed.text);
        if (text != null)
        {
            _input.KeyDown(PhysicalKey.ControlLeft); _input.KeyDown(PhysicalKey.KeyA); _input.KeyUp(PhysicalKey.KeyA); _input.KeyUp(PhysicalKey.ControlLeft);
            if (text.Length > 0) _input.TypeText(text);
            else { _input.KeyDown(PhysicalKey.Backspace); _input.KeyUp(PhysicalKey.Backspace); }
        }
        _steps.Enqueue(() => { }); _steps.Enqueue(() => NxPointer.Unfocus = true);
    }
}

internal sealed class NxPointer : MonoBehaviour   // the console draws no mouse pointer: the game's own pointer picture, on top of everything
{
    private static readonly FieldInfo Picture = typeof(UnityEngine.Cursor).GetField("_lastTexture", BindingFlags.NonPublic | BindingFlags.Static);
    private static readonly FieldInfo Hotspot = typeof(UnityEngine.Cursor).GetField("_lastHotspot", BindingFlags.NonPublic | BindingFlags.Static);
    private static NxPointer _instance;
    public static bool Unfocus;

    public static void Ensure()
    {
        if (_instance != null || Current.Root == null) return;
        var o = new GameObject("NxPointer");
        DontDestroyOnLoad(o);
        _instance = o.AddComponent<NxPointer>();
    }
    public void OnGUI()
    {
        GUI.depth = -30000;
        if (Event.current.type != EventType.Repaint) return;
        if (Unfocus) { Unfocus = false; UI.UnfocusCurrentTextField(); }
        if (!NxInput.ShowPointer || !UnityEngine.Cursor.visible) return;
        // The engine draws its windows after all OnGUI code: what is drawn here would lie below them. So the pointer goes onto the
        // top layer of the interface, which nothing else uses.
        object to = GuiBackend.Current, below = null;
        _layer ??= to?.GetType().GetField("drawList", BindingFlags.NonPublic | BindingFlags.Instance);
        _top ??= _layer?.FieldType.Assembly.GetType("Brutal.ImGuiApi.ImGui")?.GetMethod("GetForegroundDrawList");
        if (_top != null) { below = _layer.GetValue(to); _layer.SetValue(to, _top.Invoke(null, new object[] { null })); }
        try { Draw(NxInput.PointerPosition); }
        finally { if (below != null) _layer.SetValue(to, below); }
    }
    private static FieldInfo _layer;
    private static MethodInfo _top;
    private static void Draw(Vector2 p)
    {
        if (Picture?.GetValue(null) is Texture2D t && t != null)
        {
            Vector2 hot = Hotspot?.GetValue(null) is Vector2 v ? v : Vector2.zero;
            GUI.DrawTexture(new Rect(p.x - hot.x, p.y - hot.y, t.width, t.height), t);
        }
        else GUI.DrawTexture(new Rect(p.x - 3, p.y - 3, 6, 6), Texture2D.whiteTexture);
    }
}
