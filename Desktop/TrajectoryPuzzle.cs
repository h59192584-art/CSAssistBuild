using System;
using System.Collections;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Web.Script.Serialization;

namespace CSAssist.Desktop
{
    internal sealed class TrajectoryPoint
    {
        public double Dx { get; private set; }
        public double Dy { get; private set; }
        public double SpeedMultiplier { get; private set; }
        public double TimeMs { get; private set; }

        public TrajectoryPoint(double dx, double dy, double speedMultiplier, double timeMs)
        {
            Dx = dx;
            Dy = dy;
            SpeedMultiplier = speedMultiplier;
            TimeMs = timeMs;
        }
    }

    internal sealed class TrajectoryDocument
    {
        private readonly List<TrajectoryPoint> points;

        public IList<TrajectoryPoint> Points { get { return points.AsReadOnly(); } }
        public int Count { get { return points.Count; } }
        public double FirstTimeMs { get { return points.Count == 0 ? 0.0 : points[0].TimeMs; } }
        public double LastTimeMs { get { return points.Count == 0 ? 0.0 : points[points.Count - 1].TimeMs; } }
        public double DurationMs { get { return Math.Max(0.0, LastTimeMs - FirstTimeMs); } }

        private TrajectoryDocument(List<TrajectoryPoint> values)
        {
            points = values;
        }

        public static TrajectoryDocument Load(string path)
        {
            if (string.IsNullOrWhiteSpace(path))
                throw new ArgumentException("请选择轨迹 JSON 文件。", "path");
            if (!File.Exists(path))
                throw new FileNotFoundException("轨迹 JSON 文件不存在。", path);

            string json = File.ReadAllText(path);
            return Parse(json);
        }

        public static TrajectoryDocument Parse(string jsonText)
        {
            if (string.IsNullOrWhiteSpace(jsonText))
                throw new InvalidDataException("JSON 文件为空。");

            var serializer = new JavaScriptSerializer { MaxJsonLength = 4 * 1024 * 1024 };
            object parsed;
            try
            {
                parsed = serializer.DeserializeObject(jsonText);
            }
            catch (Exception ex)
            {
                throw new InvalidDataException("JSON 格式解析失败：" + ex.Message, ex);
            }

            var root = parsed as Dictionary<string, object>;
            if (root == null)
                throw new InvalidDataException("JSON 顶层必须是对象。");

            object rawTrajectory;
            if (!root.TryGetValue("trajectory", out rawTrajectory))
                throw new InvalidDataException("JSON 缺少 trajectory 数组。");

            var items = rawTrajectory as IList;
            if (items == null)
                throw new InvalidDataException("trajectory 必须是数组。");
            if (items.Count == 0)
                throw new InvalidDataException("trajectory 数组为空，没有可执行的轨迹点。");
            if (items.Count > 100000)
                throw new InvalidDataException("轨迹点超过 100000 条，拒绝加载。");

            var result = new List<TrajectoryPoint>(items.Count);
            double previousTime = -1.0;

            for (int i = 0; i < items.Count; ++i)
            {
                var item = items[i] as Dictionary<string, object>;
                if (item == null)
                    throw new InvalidDataException("trajectory[" + i.ToString(CultureInfo.InvariantCulture) + "] 必须是对象。");

                double dx = ReadNumber(item, "dx", 0.0, true, i);
                double dy = ReadNumber(item, "dy", 0.0, true, i);
                double speed = ReadNumber(item, "speed_multiplier", 1.0, false, i);
                double time = ReadNumber(item, "time_ms", 0.0, true, i);

                if (speed < 0.0)
                    throw new InvalidDataException("trajectory[" + i.ToString(CultureInfo.InvariantCulture) + "].speed_multiplier 不能为负数。");
                if (time < 0.0 || time < previousTime)
                    throw new InvalidDataException("time_ms 必须非负且按非递减顺序排列（trajectory[" + i.ToString(CultureInfo.InvariantCulture) + "]）。");

                previousTime = time;
                result.Add(new TrajectoryPoint(dx, dy, speed, time));
            }

            return new TrajectoryDocument(result);
        }

        private static double ReadNumber(Dictionary<string, object> item, string key,
            double defaultValue, bool required, int index)
        {
            object value;
            if (!item.TryGetValue(key, out value))
            {
                if (required)
                    throw new InvalidDataException("trajectory[" + index.ToString(CultureInfo.InvariantCulture) + "] 缺少字段 " + key + "。");
                return defaultValue;
            }

            if (value == null || value is string || value is bool || !(value is IConvertible))
                throw new InvalidDataException("trajectory[" + index.ToString(CultureInfo.InvariantCulture) + "]." + key + " 必须是数字。");

            double number;
            try
            {
                number = Convert.ToDouble(value, CultureInfo.InvariantCulture);
            }
            catch (Exception ex)
            {
                throw new InvalidDataException("trajectory[" + index.ToString(CultureInfo.InvariantCulture) + "]." + key + " 不是有效数字。", ex);
            }

            if (double.IsNaN(number) || double.IsInfinity(number))
                throw new InvalidDataException("trajectory[" + index.ToString(CultureInfo.InvariantCulture) + "]." + key + " 必须是有限数字。");

            return number;
        }

        internal static void SelfTest()
        {
            const string sample = "{\"metadata\":{\"duration_ms\":100},\"speed_curve\":[],\"trajectory\":[{\"dx\":0,\"dy\":0,\"speed_multiplier\":1,\"time_ms\":10},{\"dx\":5.81,\"dy\":3.28,\"speed_multiplier\":1,\"time_ms\":110}],\"version\":\"1.0\"}";
            TrajectoryDocument document = Parse(sample);
            if (document.Count != 2 || Math.Abs(document.DurationMs - 100.0) > 1e-9)
                throw new Exception("trajectory JSON parse/duration self-test failed");
            if (Math.Abs(TrajectoryPlayer.ScaledOffsetMs(110.0, 10.0, 0.5) - 200.0) > 1e-9)
                throw new Exception("trajectory playback-rate self-test failed");

            bool rejected = false;
            try { Parse("{\"trajectory\":[{\"dx\":0,\"dy\":0,\"time_ms\":10},{\"dx\":0,\"dy\":0,\"time_ms\":9}]}"); }
            catch (InvalidDataException) { rejected = true; }
            if (!rejected) throw new Exception("trajectory time-order validation self-test failed");

            rejected = false;
            try { Parse("{\"trajectory\":[{\"dx\":0,\"dy\":0,\"speed_multiplier\":-1,\"time_ms\":0}]}"); }
            catch (InvalidDataException) { rejected = true; }
            if (!rejected) throw new Exception("trajectory speed-multiplier validation self-test failed");

            var chord = new MouseChordState(false, false);
            if (chord.SetLeft(true) || !chord.SetRight(true) || chord.SetRight(true))
                throw new Exception("mouse chord first-edge self-test failed");
            if (chord.SetLeft(false) || !chord.SetLeft(true))
                throw new Exception("mouse chord re-arm self-test failed");
            chord.SetRight(false);
            chord.SetLeft(false);
        }
    }

    internal sealed class MouseChordState
    {
        private bool leftDown;
        private bool rightDown;
        private bool latched;

        public MouseChordState(bool initialLeftDown, bool initialRightDown)
        {
            leftDown = initialLeftDown;
            rightDown = initialRightDown;
            latched = leftDown && rightDown;
        }

        public bool SetLeft(bool down)
        {
            leftDown = down;
            return Evaluate();
        }

        public bool SetRight(bool down)
        {
            rightDown = down;
            return Evaluate();
        }

        private bool Evaluate()
        {
            if (!leftDown || !rightDown)
            {
                latched = false;
                return false;
            }

            if (latched) return false;
            latched = true;
            return true;
        }
    }

    internal sealed class GlobalMouseChordHook : IDisposable
    {
        private const int WH_MOUSE_LL = 14;
        private const int HC_ACTION = 0;
        private const int WM_LBUTTONDOWN = 0x0201;
        private const int WM_LBUTTONUP = 0x0202;
        private const int WM_RBUTTONDOWN = 0x0204;
        private const int WM_RBUTTONUP = 0x0205;
        private const int WM_NCLBUTTONDOWN = 0x00A1;
        private const int WM_NCLBUTTONUP = 0x00A2;
        private const int WM_NCRBUTTONDOWN = 0x00A4;
        private const int WM_NCRBUTTONUP = 0x00A5;
        private const uint LLMHF_INJECTED = 0x00000001;
        private const uint LLMHF_LOWER_IL_INJECTED = 0x00000002;

        [StructLayout(LayoutKind.Sequential)]
        private struct Point
        {
            public int X;
            public int Y;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct MouseHookStruct
        {
            public Point Pt;
            public uint MouseData;
            public uint Flags;
            public uint Time;
            public UIntPtr ExtraInfo;
        }

        private delegate IntPtr HookProc(int code, IntPtr wParam, IntPtr lParam);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern IntPtr SetWindowsHookEx(int idHook, HookProc callback, IntPtr module, uint threadId);

        [DllImport("user32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool UnhookWindowsHookEx(IntPtr hook);

        [DllImport("user32.dll")]
        private static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr wParam, IntPtr lParam);

        [DllImport("kernel32.dll", CharSet = CharSet.Auto, SetLastError = true)]
        private static extern IntPtr GetModuleHandle(string moduleName);

        [DllImport("user32.dll")]
        private static extern short GetAsyncKeyState(int virtualKey);

        private readonly HookProc callback;
        private readonly Action triggered;
        private readonly MouseChordState state;
        private IntPtr hook;
        private volatile bool disposed;

        public GlobalMouseChordHook(Action onTriggered)
        {
            if (onTriggered == null) throw new ArgumentNullException("onTriggered");
            triggered = onTriggered;
            bool left = (GetAsyncKeyState(0x01) & 0x8000) != 0;
            bool right = (GetAsyncKeyState(0x02) & 0x8000) != 0;
            state = new MouseChordState(left, right);
            callback = HookCallback;
            hook = SetWindowsHookEx(WH_MOUSE_LL, callback, GetModuleHandle(null), 0);
            if (hook == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error(), "无法安装全局鼠标钩子。");
        }

        private IntPtr HookCallback(int code, IntPtr wParam, IntPtr lParam)
        {
            if (code == HC_ACTION && !disposed)
            {
                MouseHookStruct data = (MouseHookStruct)Marshal.PtrToStructure(lParam, typeof(MouseHookStruct));
                // Ignore SendInput/other injected button events. The chord is physical-user-input only.
                if ((data.Flags & (LLMHF_INJECTED | LLMHF_LOWER_IL_INJECTED)) == 0)
                {
                    int message = wParam.ToInt32();
                    bool fire = false;
                    if (message == WM_LBUTTONDOWN || message == WM_NCLBUTTONDOWN)
                        fire = state.SetLeft(true);
                    else if (message == WM_LBUTTONUP || message == WM_NCLBUTTONUP)
                        state.SetLeft(false);
                    else if (message == WM_RBUTTONDOWN || message == WM_NCRBUTTONDOWN)
                        fire = state.SetRight(true);
                    else if (message == WM_RBUTTONUP || message == WM_NCRBUTTONUP)
                        state.SetRight(false);

                    if (fire)
                    {
                        try { ThreadPool.QueueUserWorkItem(_ => { try { triggered(); } catch { } }); }
                        catch { }
                    }
                }
            }
            return CallNextHookEx(hook, code, wParam, lParam);
        }

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            if (hook != IntPtr.Zero)
            {
                UnhookWindowsHookEx(hook);
                hook = IntPtr.Zero;
            }
        }
    }

    internal static class TrajectoryPlayer
    {
        private const int INPUT_MOUSE = 0;
        private const uint MOUSEEVENTF_MOVE = 0x0001;
        private const int VK_ESCAPE = 0x1B;

        [StructLayout(LayoutKind.Sequential)]
        private struct MouseInput
        {
            public int Dx;
            public int Dy;
            public uint MouseData;
            public uint Flags;
            public uint Time;
            public UIntPtr ExtraInfo;
        }

        [StructLayout(LayoutKind.Explicit)]
        private struct InputUnion
        {
            [FieldOffset(0)] public MouseInput Mouse;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct Input
        {
            public uint Type;
            public InputUnion Data;
        }

        [DllImport("user32.dll", SetLastError = true)]
        private static extern uint SendInput(uint count, ref Input inputs, int size);

        [DllImport("user32.dll")]
        private static extern short GetAsyncKeyState(int virtualKey);

        internal static double ScaledOffsetMs(double eventTimeMs, double firstTimeMs, double playbackRate)
        {
            if (double.IsNaN(playbackRate) || double.IsInfinity(playbackRate) ||
                playbackRate < 0.10 || playbackRate > 1.00)
                throw new ArgumentOutOfRangeException("playbackRate");
            return Math.Max(0.0, eventTimeMs - firstTimeMs) / playbackRate;
        }

        public static void Play(TrajectoryDocument document, double playbackRate,
            CancellationToken cancellation, Action<int, int> progress)
        {
            if (document == null) throw new ArgumentNullException("document");
            if (document.Count == 0) throw new InvalidOperationException("轨迹为空。");
            if (playbackRate < 0.10 || playbackRate > 1.00 ||
                double.IsNaN(playbackRate) || double.IsInfinity(playbackRate))
                throw new ArgumentOutOfRangeException("playbackRate", "播放速率必须在 0.10x 到 1.00x 之间。");

            long start = Stopwatch.GetTimestamp();
            IList<TrajectoryPoint> points = document.Points;
            double firstTime = document.FirstTimeMs;
            double fractionalX = 0.0;
            double fractionalY = 0.0;
            int count = points.Count;
            long lastProgressAt = start;

            for (int i = 0; i < count; ++i)
            {
                cancellation.ThrowIfCancellationRequested();
                double offsetMs = ScaledOffsetMs(points[i].TimeMs, firstTime, playbackRate);
                double ticksValue = offsetMs * Stopwatch.Frequency / 1000.0;
                if (double.IsNaN(ticksValue) || double.IsInfinity(ticksValue) ||
                    ticksValue > long.MaxValue - start)
                    throw new InvalidDataException("轨迹时间过长，无法安全调度。");
                long target = start + (long)Math.Round(ticksValue, MidpointRounding.AwayFromZero);
                WaitUntil(target, cancellation);

                TrajectoryPoint point = points[i];
                fractionalX += -point.Dx * point.SpeedMultiplier;
                fractionalY += point.Dy * point.SpeedMultiplier;
                if (double.IsNaN(fractionalX) || double.IsInfinity(fractionalX) ||
                    double.IsNaN(fractionalY) || double.IsInfinity(fractionalY) ||
                    Math.Abs(fractionalX) > int.MaxValue || Math.Abs(fractionalY) > int.MaxValue)
                    throw new InvalidDataException("累计鼠标位移超出 Windows SendInput 整数范围。");

                int moveX = (int)Math.Round(fractionalX, MidpointRounding.AwayFromZero);
                int moveY = (int)Math.Round(fractionalY, MidpointRounding.AwayFromZero);
                fractionalX -= moveX;
                fractionalY -= moveY;
                SendRelativeMove(moveX, moveY);

                long progressNow = Stopwatch.GetTimestamp();
                if (progress != null &&
                    (i + 1 == count || progressNow - lastProgressAt >= Stopwatch.Frequency / 10))
                {
                    lastProgressAt = progressNow;
                    progress(i + 1, count);
                }
            }
        }

        private static void WaitUntil(long targetTimestamp, CancellationToken cancellation)
        {
            while (true)
            {
                cancellation.ThrowIfCancellationRequested();
                if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0)
                    throw new OperationCanceledException("用户按下 ESC 中止轨迹。");

                long remainingTicks = targetTimestamp - Stopwatch.GetTimestamp();
                if (remainingTicks <= 0) return;

                double remainingMs = remainingTicks * 1000.0 / Stopwatch.Frequency;
                if (remainingMs > 2.0)
                    Thread.Sleep(1);
                else
                    Thread.Yield();
            }
        }

        private static void SendRelativeMove(int dx, int dy)
        {
            if (dx == 0 && dy == 0) return;

            Input input = new Input();
            input.Type = INPUT_MOUSE;
            input.Data.Mouse.Dx = dx;
            input.Data.Mouse.Dy = dy;
            input.Data.Mouse.Flags = MOUSEEVENTF_MOVE;
            input.Data.Mouse.MouseData = 0;
            input.Data.Mouse.Time = 0;
            input.Data.Mouse.ExtraInfo = UIntPtr.Zero;

            uint sent = SendInput(1, ref input, Marshal.SizeOf(typeof(Input)));
            if (sent != 1)
                throw new Win32Exception(Marshal.GetLastWin32Error(),
                    "SendInput 发送鼠标移动失败。请检查权限或游戏输入限制。");
        }
    }
}