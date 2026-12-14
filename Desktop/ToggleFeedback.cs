using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;

namespace CSAssist.Desktop {
 /// <summary>
 /// Audible and on-screen confirmation for the toggles the native core reports as
 /// "[TOGGLE] name=0|1". Each parameter owns its own pitch, so the operator can
 /// tell which switch changed without looking away from the game. The overlay is
 /// a click-through, never-activated window; it is only visible when the game
 /// runs windowed or borderless, which is the mode this build targets anyway.
 /// </summary>
 internal sealed class ToggleFeedback : IDisposable {
  [DllImport("kernel32.dll")] static extern bool Beep(int frequency,int duration);
  [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr hwnd,int index);
  [DllImport("user32.dll")] static extern int SetWindowLong(IntPtr hwnd,int index,int value);

  const int GWL_EXSTYLE=-20;
  const int WS_EX_TRANSPARENT=0x20;
  const int WS_EX_TOOLWINDOW=0x80;
  const int WS_EX_NOACTIVATE=0x08000000;

  static readonly string[] ClassNames={"BODY","HEAD","TEAMMATE","AI","TOOL","DOWN","FYB"};

  readonly Window owner;
  readonly Func<bool> soundEnabled;
  readonly Func<bool> overlayEnabled;
  Window toast;
  TextBlock label;
  DispatcherTimer hideTimer;
  DateTime hideAt;

  public ToggleFeedback(Window owner,Func<bool> sound,Func<bool> overlay) {
   this.owner=owner;
   this.soundEnabled=sound;
   this.overlayEnabled=overlay;
  }

  public void Handle(string line) {
   if(line==null||!line.StartsWith("[TOGGLE] ",StringComparison.Ordinal))return;
   var payload=line.Substring(9).Trim();
   var eq=payload.IndexOf('=');
   if(eq<=0)return;
   var name=payload.Substring(0,eq).Trim();
   var value=payload.Substring(eq+1).Trim();
   var on=value=="1";
   var text=Describe(name,on);
   if(text==null)return;
   if(soundEnabled!=null&&soundEnabled())Tone(name,on);
   if(overlayEnabled!=null&&overlayEnabled())Show(text,on);
  }

  static string Describe(string name,bool on) {
   if(name=="trigger")return on?"扳机 ON":"扳机 OFF";
   if(name.StartsWith("class",StringComparison.Ordinal)&&
      int.TryParse(name.Substring(5),out var index)&&index>=0&&index<ClassNames.Length)
    return ClassNames[index]+(on?"  ON":"  OFF");
   return null;
  }

  static void Tone(string name,bool on) {
   int frequency=700;
   if(name=="trigger")frequency=on?1250:420;
   else if(name.StartsWith("class",StringComparison.Ordinal)&&
           int.TryParse(name.Substring(5),out var index))
    frequency=520+index*95;
   if(on)frequency+=160;
   var level=frequency;
   var length=on?90:60;
   Task.Run(()=>{ try { Beep(level,length); } catch { } });
  }

  void Show(string text,bool on) {
   var dispatcher=owner.Dispatcher;
   if(!dispatcher.CheckAccess()) { dispatcher.BeginInvoke(new Action(()=>Show(text,on))); return; }
   if(toast==null) {
    label=new TextBlock{FontSize=26,FontWeight=FontWeights.SemiBold,
      Foreground=on?new SolidColorBrush(Color.FromRgb(140,240,160)):new SolidColorBrush(Color.FromRgb(240,150,150))};
    toast=new Window{
      WindowStyle=WindowStyle.None,AllowsTransparency=true,Background=Brushes.Transparent,
      Topmost=true,ShowInTaskbar=false,ShowActivated=false,ResizeMode=ResizeMode.NoResize,
      SizeToContent=SizeToContent.WidthAndHeight,IsHitTestVisible=false,Focusable=false,
      Content=new Border{Background=new SolidColorBrush(Color.FromArgb(190,16,16,18)),
        BorderBrush=new SolidColorBrush(Color.FromArgb(210,90,90,100)),BorderThickness=new Thickness(2),
        CornerRadius=new CornerRadius(10),Padding=new Thickness(22,10,22,10),Child=label}
    };
    toast.SourceInitialized+=(s,e)=>{
     var hwnd=new WindowInteropHelper(toast).Handle;
     SetWindowLong(hwnd,GWL_EXSTYLE,
      GetWindowLong(hwnd,GWL_EXSTYLE)|WS_EX_TRANSPARENT|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE);
    };
    hideTimer=new DispatcherTimer{Interval=TimeSpan.FromMilliseconds(150)};
    hideTimer.Tick+=(s,e)=>{
     if(toast==null||!toast.IsVisible)return;
     if(DateTime.UtcNow>=hideAt){toast.Hide();hideTimer.Stop();}
    };
   }
   label.Text=text;
   toast.Show();
   toast.UpdateLayout();
   toast.Left=Math.Max(0,(SystemParameters.PrimaryScreenWidth-toast.ActualWidth)/2);
   toast.Top=Math.Max(0,SystemParameters.PrimaryScreenHeight*0.12);
   hideAt=DateTime.UtcNow.AddMilliseconds(1100);
   if(!hideTimer.IsEnabled)hideTimer.Start();
  }

  public void Dispose() {
   if(hideTimer!=null)hideTimer.Stop();
   if(toast!=null) {
    toast.Close();
    toast=null;
   }
  }
 }
}
