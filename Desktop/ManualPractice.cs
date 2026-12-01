using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;

namespace CSAssist.Desktop {
 // Ordinary application-local button activation only; no synthesized input.
 internal sealed class ManualPracticeWindow:Window {
  long count;
  readonly TextBlock total=new TextBlock{Text="0",FontSize=38,HorizontalAlignment=HorizontalAlignment.Center};
  readonly Button action=new Button{Content="按空格 / Enter 或点击这里",MinHeight=108,FontSize=23,Margin=new Thickness(0,12,0,12)};
  internal ManualPracticeWindow(){
   Title="左手单键操作练习";Width=570;Height=370;MinWidth=400;MinHeight=340;WindowStartupLocation=WindowStartupLocation.CenterOwner;
   var p=new StackPanel{Margin=new Thickness(22)};Content=p;
   p.Children.Add(new TextBlock{Text="仅记录你主动完成的本窗口按钮操作。可用左手按空格或 Enter，不要求右手点击。",TextWrapping=TextWrapping.Wrap,FontSize=17});
   AutomationProperties.SetName(action,"手动单键练习按钮");
   p.Children.Add(action);p.Children.Add(total);
   var reset=new Button{Content="清零",MinHeight=38};p.Children.Add(reset);
   action.Click+=(s,e)=>Register();
   action.PreviewKeyDown+=(s,e)=>{
    if(e.Key==Key.Enter){e.Handled=true;if(!e.IsRepeat)Register();}
    else if(e.Key==Key.Space&&e.IsRepeat)e.Handled=true;
   };
   reset.Click+=(s,e)=>{count=0;total.Text="0";Keyboard.Focus(action);};
   Loaded+=(s,e)=>Keyboard.Focus(action);
   PreviewKeyDown+=(s,e)=>{if(e.Key==Key.Escape){e.Handled=true;Close();}};
  }
  void Register(){if(count<long.MaxValue)count++;total.Text=count.ToString();}
 }
}
