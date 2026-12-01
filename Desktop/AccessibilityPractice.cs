using System;
using System.Diagnostics;
using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;

namespace CSAssist.Desktop {
 // Local practice events only. No global input injection, capture or external detector.
 internal sealed class PracticeClickGate {
  internal enum Action { None, Click, Down, Up }
  readonly long delay, hold, cooldown;
  readonly bool longPress;
  long? entered;
  long until, releasedAt=long.MinValue, last=long.MinValue;
  bool latched, pressed;
  internal PracticeClickGate(int delayMs,int holdMs,int cooldownMs,bool longPress) {
   if(delayMs<0||delayMs>10000||holdMs<1||holdMs>10000||cooldownMs<0||cooldownMs>60000)
    throw new ArgumentOutOfRangeException("practice timing");
   delay=delayMs;hold=holdMs;cooldown=cooldownMs;this.longPress=longPress;
  }
  internal Action Step(long now,bool authorized,bool nearby) {
   // Out-of-order clock values fail closed. Never extend an active press.
   if(now<last){authorized=false;now=last;}
   last=now;
   if(!authorized||!nearby) {
    entered=null;latched=false;
    if(pressed){pressed=false;releasedAt=now;return Action.Up;}
    return Action.None;
   }
   if(pressed) {
    if(now<until)return Action.None;
    pressed=false;releasedAt=now;return Action.Up;
   }
   if(latched)return Action.None;
   if(releasedAt!=long.MinValue&&now-releasedAt<cooldown){entered=null;return Action.None;}
   if(!entered.HasValue)entered=now;
   if(now-entered.Value<delay)return Action.None;
   latched=true;entered=null;
   if(longPress){pressed=true;until=now+hold;return Action.Down;}
   releasedAt=now;return Action.Click;
  }
  internal static void SelfTest() {
   void Expect(Action actual,Action expected,string name) {if(actual!=expected)throw new Exception("practice click: "+name);}
   var s=new PracticeClickGate(30,100,100,false);
   Expect(s.Step(0,false,true),Action.None,"right button required");
   Expect(s.Step(1,true,true),Action.None,"dwell begins");
   Expect(s.Step(30,true,true),Action.None,"before dwell threshold");
   Expect(s.Step(31,true,true),Action.Click,"dwell threshold");
   Expect(s.Step(32,true,true),Action.None,"one click per entry");
   Expect(s.Step(40,true,false),Action.None,"exit rearms");
   Expect(s.Step(50,true,true),Action.None,"cooldown");
   Expect(s.Step(131,true,true),Action.None,"dwell after cooldown");
   Expect(s.Step(161,true,true),Action.Click,"second entry");
   var h=new PracticeClickGate(0,100,20,true);
   Expect(h.Step(0,true,true),Action.Down,"long press");
   Expect(h.Step(99,true,true),Action.None,"still held");
   Expect(h.Step(100,true,true),Action.Up,"duration ended");
   Expect(h.Step(200,true,true),Action.None,"latched");
   Expect(h.Step(201,false,true),Action.None,"right release rearms");
   Expect(h.Step(202,true,true),Action.Down,"rearmed");
   Expect(h.Step(203,false,true),Action.Up,"cancel releases");
   Expect(h.Step(204,true,true),Action.None,"cancel cooldown");
   Expect(h.Step(223,true,true),Action.Down,"cooldown boundary");
   Expect(h.Step(224,true,false),Action.Up,"exit releases");
   Expect(h.Step(244,true,true),Action.Down,"restart");
   Expect(h.Step(243,true,true),Action.Up,"backwards time releases");
   var d=new PracticeClickGate(10,1,0,false);
   Expect(d.Step(0,true,true),Action.None,"dwell start");
   Expect(d.Step(9,false,true),Action.None,"interrupted dwell");
   Expect(d.Step(10,true,true),Action.None,"fresh dwell");
   Expect(d.Step(19,true,true),Action.None,"no carryover");
   Expect(d.Step(20,true,true),Action.Click,"fresh dwell done");
  }
 }
 internal sealed class AccessibilityPracticeWindow : Window {
  readonly DispatcherTimer timer=new DispatcherTimer{Interval=TimeSpan.FromMilliseconds(16)};
  readonly Stopwatch clock=Stopwatch.StartNew();
  readonly Canvas area=new Canvas{Height=300,MinWidth=300,Focusable=true,Background=Brushes.MidnightBlue,ClipToBounds=true};
  readonly Rectangle target=new Rectangle{Stroke=Brushes.LightGreen,StrokeThickness=1};
  readonly Ellipse cross=new Ellipse{Width=12,Height=12,Stroke=Brushes.White,StrokeThickness=2,IsHitTestVisible=false};
  readonly TextBlock status=new TextBlock{TextWrapping=TextWrapping.Wrap,Margin=new Thickness(0,8,0,8)};
  readonly ComboBox mode=new ComboBox(), origin=new ComboBox(), click=new ComboBox(), key=new ComboBox();
  readonly TextBox dwell=new TextBox{Text="30"},hold=new TextBox{Text="100"},cool=new TextBox{Text="200"};
  readonly Button start=new Button{Content="开始练习"},stop=new Button{Content="停止"};
  PracticeClickGate gate;
  bool active,held;
  int count;
  long started,lastTick;
  public AccessibilityPracticeWindow() {
   Title="离线无障碍点击练习";Width=760;Height=650;MinWidth=600;MinHeight=570;
   WindowStartupLocation=WindowStartupLocation.CenterOwner;
   var p=new StackPanel{Margin=new Thickness(18)};
   Content=new ScrollViewer{Content=p,VerticalScrollBarVisibility=ScrollBarVisibility.Auto};
   p.Children.Add(new TextBlock{Text="仅本窗口内自动变化尺寸的矩形练习图形。交互区域与图形边界一致，无需调整半径。右键按住为强制条件。不发送系统鼠标事件，不读取其他应用画面。",TextWrapping=TextWrapping.Wrap,Margin=new Thickness(0,0,0,12)});
   mode.ItemsSource=new[]{"右键 + 辅助热键","仅右键（本窗口自动）"};mode.SelectedIndex=0;
   origin.ItemsSource=new[]{"练习区中心","练习区鼠标位置"};origin.SelectedIndex=0;
   click.ItemsSource=new[]{"单击","长按"};click.SelectedIndex=0;
   key.ItemsSource=new[]{Key.F2,Key.F3,Key.F4,Key.F7,Key.F8,Key.F9,Key.F10,Key.F11,Key.F12,Key.Space};key.SelectedItem=Key.F8;
   Add(p,"授权模式",mode);Add(p,"参考位置",origin);Add(p,"点击模式",click);Add(p,"辅助热键",key);
   Add(p,"触发等待 (ms)",dwell);Add(p,"长按持续 (ms)",hold);Add(p,"释放后冷却 (ms)",cool);p.Children.Add(new TextBlock{Text="交互区域：练习图形当前边界（100%，自动随尺寸变化）",TextWrapping=TextWrapping.Wrap,Margin=new Thickness(0,4,0,4)});
   var buttons=new StackPanel{Orientation=Orientation.Horizontal};
   start.Margin=new Thickness(0,8,8,8);stop.Margin=new Thickness(0,8,8,8);stop.IsEnabled=false;
   buttons.Children.Add(start);buttons.Children.Add(stop);p.Children.Add(buttons);
   area.Children.Add(target);area.Children.Add(cross);target.IsHitTestVisible=false;
   p.Children.Add(area);p.Children.Add(status);
   status.Text="未启用。先开始练习，再将鼠标置于练习区内并按住右键。ESC、失焦、离开练习区会停止或取消本地动作。";
   start.Click+=(s,e)=>Begin();stop.Click+=(s,e)=>End("手动停止");
   timer.Tick+=(s,e)=>Tick();
   area.MouseLeave+=(s,e)=>CancelLocal("离开练习区");
   area.PreviewMouseRightButtonUp+=(s,e)=>CancelLocal("右键释放");
   PreviewKeyDown+=(s,e)=>{if(e.Key==Key.Escape){End("ESC 停止");e.Handled=true;}};
   PreviewKeyUp+=(s,e)=>{if(mode.SelectedIndex==0&&key.SelectedItem is Key k&&e.Key==k)CancelLocal("辅助热键释放");};
   Deactivated+=(s,e)=>End("窗口失焦");
   Closed+=(s,e)=>End("窗口关闭");
  }
  static void Add(Panel p,string title,Control c) {
   var row=new DockPanel{Margin=new Thickness(0,2,0,2)};var label=new TextBlock{Text=title,Width=160,VerticalAlignment=VerticalAlignment.Center};
   DockPanel.SetDock(label,Dock.Left);row.Children.Add(label);c.MinHeight=24;row.Children.Add(c);p.Children.Add(row);
  }
  static int Read(TextBox box,int min,int max) {
   if(!int.TryParse(box.Text,NumberStyles.Integer,CultureInfo.InvariantCulture,out int v)||v<min||v>max)
    throw new ArgumentException("请输入 "+min+" 至 "+max+" 之间的整数");
   return v;
  }
  void SetEdits(bool enabled) {
   foreach(Control c in new Control[]{mode,origin,click,key,dwell,hold,cool})c.IsEnabled=enabled;
   start.IsEnabled=enabled;stop.IsEnabled=!enabled;
  }
  void Begin() {
   try {
    var d=Read(dwell,0,10000);var h=Read(hold,1,10000);var c=Read(cool,0,60000);
    gate=new PracticeClickGate(d,h,c,click.SelectedIndex==1);
    count=0;held=false;active=true;started=lastTick=clock.ElapsedMilliseconds;
    SetEdits(false);Keyboard.Focus(area);timer.Start();Tick();
   }catch(Exception e){End("参数错误："+e.Message);}
  }
  void Apply(PracticeClickGate.Action a) {
   switch(a) {
    case PracticeClickGate.Action.Click: count++;break;
    case PracticeClickGate.Action.Down: held=true;count++;break;
    case PracticeClickGate.Action.Up: held=false;break;
   }
  }
  void CancelLocal(string reason) {
   if(!active||gate==null)return;
   Apply(gate.Step(clock.ElapsedMilliseconds,false,false));
   held=false;target.Fill=Brushes.Transparent;status.Text="已取消本地动作："+reason+"；累计 "+count;
  }
  void End(string reason) {
   CancelLocal(reason);active=false;held=false;timer.Stop();SetEdits(true);
   target.Fill=Brushes.Transparent;status.Text=reason+"；累计本地触发 "+count;
  }
  void Tick() {
   if(!active||gate==null)return;
   long now=clock.ElapsedMilliseconds;
   if(!IsActive||now-lastTick>250){End("窗口失焦或计时停顿，已停止");return;}
   lastTick=now;
   double w=area.ActualWidth,h=area.ActualHeight;
   double sec=(now-started)/1000.0;
   if(!PracticeGeometry.TryBuild(w,h,sec,out Rect bounds)){
    target.Visibility=Visibility.Collapsed;CancelLocal("练习区未就绪或边界无效");return;
   }
   target.Visibility=Visibility.Visible;
   target.Width=bounds.Width;target.Height=bounds.Height;
   Canvas.SetLeft(target,bounds.Left);Canvas.SetTop(target,bounds.Top);
   Point pointer=Mouse.GetPosition(area);
   Point reference=origin.SelectedIndex==0?new Point(w/2,h/2):pointer;
   Canvas.SetLeft(cross,reference.X-6);Canvas.SetTop(cross,reference.Y-6);
   bool inside=area.IsMouseOver&&pointer.X>=0&&pointer.Y>=0&&pointer.X<=w&&pointer.Y<=h;
   bool right=Mouse.RightButton==MouseButtonState.Pressed;
   bool extra=mode.SelectedIndex==1||(key.SelectedItem is Key k&&Keyboard.IsKeyDown(k));
   bool authorized=inside&&right&&extra&&IsActive;
   bool near=PracticeGeometry.Contains(bounds,reference);
   var action=gate.Step(now,authorized,near);Apply(action);
   target.Fill=held?Brushes.Orange:action==PracticeClickGate.Action.Click?Brushes.LimeGreen:authorized&&near?Brushes.DarkGreen:Brushes.Transparent;
   status.Text="右键："+(right?"按住":"松开")+" | 授权："+(authorized?"有效":"无效")+" | 区域："+(near?"进入":"未进入")+" | 本地左键："+(held?"长按中":"释放")+" | 触发次数："+count+" | 当前图形："+bounds.Width.ToString("F1",CultureInfo.InvariantCulture)+" × "+bounds.Height.ToString("F1",CultureInfo.InvariantCulture)+" DIP";
  }
 }
}
