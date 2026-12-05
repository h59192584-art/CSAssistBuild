using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;
namespace CSAssist.Desktop {
 internal sealed class Spec {
  public string Group,Key,Label,Default,Tip; public string[] Options; public double? Min,Max; public bool Int,Bool,Live;
 }
 internal static class Settings {
  static readonly CultureInfo C=CultureInfo.InvariantCulture;
  public static readonly JavaScriptSerializer Json=new JavaScriptSerializer{MaxJsonLength=4*1024*1024};
  public static readonly List<Spec> Specs=new List<Spec>();
  static void Opt(string g,string k,string l,string d,string choices,string tip="",bool live=false){Specs.Add(new Spec{Group=g,Key=k,Label=l,Default=d,Options=choices.Split('|'),Tip=tip,Live=live});}
  static void Text(string g,string k,string l,string d,string tip="",bool live=false){Specs.Add(new Spec{Group=g,Key=k,Label=l,Default=d,Tip=tip,Live=live});}
  static void Num(string g,string k,string l,string d,double lo,double hi,bool integer=false,bool live=true,string tip=""){Specs.Add(new Spec{Group=g,Key=k,Label=l,Default=d,Min=lo,Max=hi,Int=integer,Live=live,Tip=tip});}
  static void Bool(string g,string k,string l,bool d,bool live=false,string tip=""){Specs.Add(new Spec{Group=g,Key=k,Label=l,Default=d?"true":"false",Bool=true,Live=live,Tip=tip});}
  static Settings(){
   const string m="采集与模型",r="资源与显示",x="准星设置",p="旧控制参数（V3 不使用，置信度除外）",d="设备与快捷键";
   Text(m,"model","ONNX / IR XML 文件","","导入后自动读取模型尺寸；核心启动时验证兼容性");Opt(m,"model_size","模型输入尺寸","416","256|320|416|512|640","模型文件的固定输入尺寸");Opt(m,"roi","采集 ROI","416","256|320|416|512|640|768","采集尺寸独立于模型尺寸",true);Opt(m,"capture","采集方式","monitor","monitor|window|dxgi|gdi","monitor = WGC 屏幕；window = WGC 窗口；dxgi = DXGI Desktop Duplication 屏幕；gdi = GDI BitBlt 屏幕。切换后重启推理");Text(m,"window_process","窗口进程名","hl.exe","仅在窗口采集模式使用");Text(m,"window_title","窗口标题关键词","","可选");Opt(m,"buffers","WGC 缓冲数量（仅 WGC）","2","1|2|3");Opt(m,"backend","推理后端","openvino","openvino|directml");Bool(m,"dml_gpu_input","DirectML GPU 直输（实验）",false,false,"保留为 DirectML DML1 对照实验；V4.0 实测 GPU_REMOTE + SYNC 路径明显慢于 V3.1.12 HOST。默认性能路径改为 OpenVINO GPU + FP16 推理提示 + 双 Request 吞吐流水线。仅支持 DirectML + WGC / DXGI；需重启。");Opt(m,"ov_input","OpenVINO 外部输入精度","fp32","fp32|fp16","默认 FP32 外部输入；OpenVINO GPU 内部另启用 FP16 inference_precision 提示。此项不是内部推理精度；需重启");Opt(m,"wgc_min_interval","WGC / GDI 更新间隔 (ms)","4","1|2|4","WGC：最小更新间隔；GDI：目标轮询周期；DXGI：按桌面呈现事件更新。均不保证实际 FPS；需重启");Opt(r,"requests","Request 数量","2","1|2","V4.1 默认 2 个独立 InferRequest，启用 OpenVINO THROUGHPUT 模式；1 个为 LATENCY 模式。需重启");Bool(r,"ov_async","OpenVINO 异步回调流水线",true,false,"V4.1 性能路径默认开启；与 2 个 Request 组成异步吞吐流水线，采集、推理提交和完成处理分离。需重启");Bool(m,"ov_remote","GPU 直通输入",false,false,"WGC / DXGI + OpenVINO FP32；GPU 内部缓冲复制与逐帧资源交接。启动双图案自检失败则回退 HOST 输入；保存后重启。");Opt(m,"remote_execution","GPU 直通执行方式","sync","sync|callback","sync 默认兼容模式，不依赖异步回调；callback 为原实验模式。需重启。");Opt(m,"gpu_sync","GPU 同步方式","auto","auto|fence|query","auto：同步兼容模式使用 Query；回调模式优先 Fence。可手动选择；需重启。");Opt(m,"dxgi_api","DXGI 采集接口","auto","auto|legacy","auto 优先 DuplicateOutput1；legacy 使用原 DuplicateOutput。两者保持 BGRA8；需重启。");Opt(r,"async_wake","异步线程唤醒","split","split|legacy","split 分开通知调度与完成线程；legacy 使用原共享通知；仅异步模式生效，需重启。");Opt(r,"async_priority","异步线程优先级","normal","normal|above-normal","normal 保持原优先级；above-normal 为可选实验，需重启。");Bool(r,"gpu_state_reuse","复用 GPU 状态",true,false,"复用输入绑定与尺寸常量；关闭则恢复逐帧更新，需重启。");Bool(r,"gpu_persistent_binding","GPU 持久输入绑定（Extreme）",false,false,"仅 GPU 直通生效。启动时连续八次交替图案与 HOST 输出对照；失败回退 HOST。需重启。");Bool(r,"gpu_timestamp_profile","GPU 着色器时间诊断",false,false,"启用 D3D11 时间戳；仅 GPU 直通有效，可能影响性能，需重启。");Bool(r,"ov_op_profile","OpenVINO 算子计时诊断",false,false,"记录已执行算子的耗时之和；不等同实际 GPU 总耗时，可能增加开销，需重启。");Bool(r,"ov_int8","要求 INT8 量化图",false,false,"选择校准后 IR XML；非量化模型拒绝启动。实际执行可为混合精度");Bool(r,"adaptive_gpu","GPU 自动限频",false,true,"默认关闭，避免自动降低推理帧率；需要节省资源时再手动开启");Num(r,"adaptive_min_fps","自动限频最低 FPS","30",1,180,true,true);Num(r,"gpu_high","GPU 降档阈值 (%)","85",1,100,true,true);Num(r,"gpu_low","GPU 升档阈值 (%)","65",0,99,true,true);Bool(r,"preview","显示预览",true);Num(r,"preview_fps","预览 FPS","30",1,240,true,false);Num(r,"idle_inference_fps","闲置推理上限","180",1,180,true,true,"180 且自动限频关闭时使用旧版不限速调度");Num(r,"active_inference_fps","按键推理上限","180",1,180,true,true,"180 且自动限频关闭时使用旧版不限速调度");Opt(r,"ov_queue_priority","GPU 队列优先级","medium","low|medium|high");Opt(r,"ov_queue_throttle","GPU 节流提示","low","low|medium|high","V4.1 性能配置使用 LOW throttle 提示；这是驱动提示，不是硬性占用率保证，游戏负载较高时可改 MEDIUM。需重启");
   Bool(x,"crosshair_enabled","启用准星检测",false,true);Opt(x,"crosshair_mode","颜色模式","sampled-hsv","sampled-hsv|manual-hsv|manual-rgb","准星采样快捷键仅用于 sampled-hsv",true);Text(x,"crosshair_sample_hotkey","准星颜色采样快捷键","F8","点击输入框后按下自定义按键或 Ctrl / Shift / Alt 组合键；Esc / Backspace 清空。仅 sampled-hsv 模式使用，运行中可实时修改。",true);Num(x,"crosshair_search_radius","搜索半径","36",4,200,true);Num(x,"crosshair_min_pixels","最少像素","3",1,100,true);
   foreach(var item in new[]{"h_min","h_max","s_min","s_max","v_min","v_max","rgb_r","rgb_g","rgb_b","rgb_tolerance"}){int max=item.StartsWith("h_")?179:item=="rgb_tolerance"?442:255;string def=item=="h_max"?"179":item.EndsWith("_max")||item=="rgb_g"?"255":item=="s_min"||item=="v_min"?"100":item=="rgb_tolerance"?"45":"0";Num(x,"crosshair_"+item,item.ToUpperInvariant(),def,0,max,true);}
   foreach(var axis in new[]{"x","y"})foreach(var gain in new[]{"kp","ki","kd"})Num(p,gain+"_"+axis,gain.ToUpperInvariant()+" "+axis.ToUpperInvariant(),gain=="kp"?"0.12":"0",-1000,1000);
   Num(p,"deadzone","死区 (px)","1.5",0,416);Num(p,"max_move","最大步长 (0 不限)","0",0,32767);Num(p,"smooth","平滑","0.45",0,1);Num(p,"confidence","全局置信度","0.35",0,1);Num(p,"derivative_filter_ms","微分滤波 (ms)","8",1,100);Bool(p,"direction_brake","方向反转全状态重置（可选）",false,true,"误差符号改变时清除积分、微分和平滑历史；常规输出反向制动已默认启用，通常保持关闭");Bool(p,"prediction_enabled","速度预测补偿",true,true);Num(p,"latency_comp_ms","未测下游延迟 (ms)","8",0,80,false,true,"仅表示尚未测得的输出侧延迟储备；采集帧龄与 MAKCU 软件派发 EMA 分别计算，最终共同受最大预测时间限制；不是设备 ACK 或端到端延迟");Num(p,"max_prediction_ms","最大预测 (ms)","35",0,80);Num(p,"max_lead_px","最大提前 (px)","32",0,64,false,true,"默认32px；实际提前量仍受预测时域限制，首次可信方向反转会降低该轴提前量");Num(p,"velocity_alpha","速度平滑","0.35",0.01,1);Num(p,"max_target_speed","最大目标速度","2500",50,10000);
   const string v="控制参数";
   Num(v,"v3_kp_x","V3 Kp X","0.5",0.01,1.5);Num(v,"v3_kp_y","V3 Kp Y","0.5",0.01,1.5);
   Num(v,"v3_scale_x","V3 X 轴像素/计数","1",0.01,10);Num(v,"v3_scale_y","V3 Y 轴像素/计数","1",0.01,10);
   Opt(v,"v3_latency_mode","V3 内置延迟模式","auto","auto|manual","自动：当前帧实际软件帧龄 + 手动下游延迟，首帧即生效；手动：固定总延迟。",true);
   Num(v,"v3_latency_ms","V3 手动总延迟 / 自动备用值 (ms)","50",0,200,false,true,"手动模式固定总延迟；自动模式无有效帧龄时备用。");
   Num(v,"v3_downstream_latency_ms","V3 手动下游延迟 (ms)","8",0,200,false,true,"仅自动模式叠加；含未测设备执行及显示反馈等剩余耗时。默认8ms是估计，不是实测。总值限制为200ms。");
   Num(v,"v3_predict_ms","V3 额外预测时间 (ms)","20",0,60);
   Num(v,"v3_gain_rate","V3 增益爬升","0.30",0.01,1);
   Bool(v,"v3_ff_x","V3 X 前馈及预测",true,true);Bool(v,"v3_ff_y","V3 Y 前馈及预测",false,true);
   var names=new[]{"BODY","HEAD","TEAMMATE","AI","TOOL","DOWN","FYB"};for(int i=0;i<7;i++){string g="类别 / "+names[i]+" ("+i+")",k="class"+i+"_";Bool(g,k+"enabled","参与目标选择",i<2,true);Num(g,k+"priority","优先级",i==0?"2":i==1?"1":"100",1,1000,true);Num(g,k+"x","X 位置","0.5",0,1);Num(g,k+"y","Y 位置",i==0?"0.3":"0.5",0,1);Num(g,k+"confidence","置信度","0.35",0,1);Text(g,k+"hotkey","类别切换快捷键","","点击输入框后按下组合键；Esc 清除。运行中可热更新。",true);}
   const string q="轨迹解谜";
   Bool(q,"puzzle_enabled","启用轨迹解谜",false,false,"每次启动须主动启用；左右键同时按下，任一松开即取消");
   Opt(q,"puzzle_mode","轨迹来源","json","json|stages","json：导入文件；stages：多阶段定速下移。",true);
   Text(q,"puzzle_stages","多阶段：速度(px/s),持续秒数","0,1","每阶段用逗号分隔速度和秒数；多阶段用分号分隔。例：0,0.5;20,1;10,2。按 V3 Scale Y 换算设备计数；仅 stages 模式。",true);
   Text(q,"puzzle_json","轨迹 JSON 文件","","运行中保存后，在下一次左右键同时按下时加载新轨迹",true);
   Text(q,"puzzle_process","限定前台进程名","hl.exe","填写实际游戏进程名；仅此前台窗口可启动轨迹");
   Num(q,"puzzle_rate","时间速率","1",0.1,1,false,true,"0.5 表示播放耗时翻倍；保存后下一次双键触发时生效");
   Num(q,"puzzle_scale_x","X 轴位移倍率","1",0.1,3,false,true,"保存后下一次双键触发时生效");
   Num(q,"puzzle_scale_y","Y 轴位移倍率","1",0.1,3,false,true,"保存后下一次双键触发时生效");
   Bool(d,"assist_enabled","启用设备输出",false,false,"仅限自行控制的离线测试环境；每次启动需明确启用");Text(d,"hotkey","快捷键","mouse-right");Opt(d,"hotkey_mode","触发方式","hold","hold|toggle");Opt(d,"output_mode","输出方式","udp","udp|makcu");Text(d,"receiver_ip","副机 IPv4","192.168.77.2");Num(d,"port","UDP 端口","46792",1,65535,true,false);Text(d,"makcu_port","COM 端口","COM5");Opt(d,"makcu_baud","波特率","auto","auto|4000000|115200");Opt(d,"makcu_pid_rate_hz","MAKCU 软件发送上限 (Hz)","100","100|1000","100Hz = 10ms；1000Hz = 1ms。仅为软件写入上限，不是 HID 轮询率。保存后重启推理。");
   Bool(d,"physical_motion_mask","实体鼠标位移屏蔽（双键）",false,false,"仅直连 MAKCU；有效观测 + 双键 + 输出授权。需支持完整输入自动释放的固件；默认关闭，保存后重启。仅离线测试。");
  }
  public static Dictionary<string,string> Defaults(string host){var d=Specs.ToDictionary(s=>s.Key,s=>s.Default);d["model"]=Path.Combine(host,"cs1.6-26s-416-fp16.onnx");return d;}
  public static Dictionary<string,string> Read(string path,string host){
   var d=Defaults(host);if(!File.Exists(path))return d;
   var raw=Json.Deserialize<Dictionary<string,object>>(File.ReadAllText(path,Encoding.UTF8));
   if(raw==null)throw new InvalidDataException("配置 JSON 必须是对象");
   object migrationMarker,profileMarker;
   bool dmlInputMigrationDone=raw.TryGetValue("_dml_gpu_input_v403_migrated",out migrationMarker)&&
      migrationMarker!=null&&string.Equals(Convert.ToString(migrationMarker,C),"true",StringComparison.OrdinalIgnoreCase);
   bool throughputMigrationDone=raw.TryGetValue("_v410_b580_openvino_profile_migrated",out profileMarker)&&
      profileMarker!=null&&string.Equals(Convert.ToString(profileMarker,C),"true",StringComparison.OrdinalIgnoreCase);
   foreach(var kv in raw){if(d.ContainsKey(kv.Key)&&kv.Value!=null)d[kv.Key]=kv.Value is bool?((bool)kv.Value?"true":"false"):Convert.ToString(kv.Value,C);}
   // V4.0.1/V4.0.2 saved DML1 opt-ins are reset once for V4.0.3 compatibility.
   // Preserve a deliberate opt-in only when the V4.0.3 marker was saved.
   if(!dmlInputMigrationDone)d["dml_gpu_input"]="false";
   // Upgrade untouched V4.0.3 DirectML defaults to the actual V4.1 performance path.
   // Explicit DML GPU-input experiments and customized OpenVINO profiles are preserved.
   if(!throughputMigrationDone&&d["backend"]=="directml"&&d["dml_gpu_input"]=="false"&&
      d["requests"]=="1"&&d["ov_async"]=="false"&&d["ov_remote"]=="false"&&
      d["ov_int8"]=="false"&&d["ov_input"]=="fp32"&&
      d["ov_queue_priority"]=="medium"&&d["ov_queue_throttle"]=="medium"){
    d["backend"]="openvino";d["requests"]="2";d["ov_async"]="true";
    d["ov_remote"]="false";d["ov_input"]="fp32";
    d["ov_queue_priority"]="medium";d["ov_queue_throttle"]="low";
   }
   if(d["idle_inference_fps"]=="15"&&d["active_inference_fps"]=="60"&&d["adaptive_gpu"]=="true"){d["idle_inference_fps"]="180";d["active_inference_fps"]="180";d["adaptive_gpu"]="false";}
   if(d["ov_async"]=="true"&&d["ov_queue_priority"]=="low"&&d["ov_queue_throttle"]=="high"){d["ov_async"]="false";d["ov_queue_priority"]="medium";d["ov_queue_throttle"]="medium";}
   return d;
  }
  static string NormalizeClassHotkey(string input){
   string value=(input??"").Trim().ToUpperInvariant();if(value==""||value=="NONE")return "";
   string[] parts=value.Split('+');if(parts.Length==0||parts.Any(x=>x.Trim()==""))throw new InvalidDataException("快捷键格式无效");
   bool ctrl=false,shift=false,alt=false;
   for(int i=0;i<parts.Length-1;i++){string m=parts[i].Trim();if(m=="CTRL"||m=="CONTROL"){if(ctrl)throw new InvalidDataException("快捷键重复指定 Ctrl");ctrl=true;}else if(m=="SHIFT"){if(shift)throw new InvalidDataException("快捷键重复指定 Shift");shift=true;}else if(m=="ALT"){if(alt)throw new InvalidDataException("快捷键重复指定 Alt");alt=true;}else throw new InvalidDataException("快捷键修饰键仅支持 Ctrl / Shift / Alt");}
   string key=parts[parts.Length-1].Trim();
   bool valid=(key.Length==1&&((key[0]>='A'&&key[0]<='Z')||(key[0]>='0'&&key[0]<='9')))||
      System.Text.RegularExpressions.Regex.IsMatch(key,@"^F([1-9]|1[0-2])$")||
      System.Text.RegularExpressions.Regex.IsMatch(key,@"^NUMPAD[0-9]$")||
      new[]{"SPACE","TAB","ENTER","BACKSPACE","HOME","END","INSERT","DELETE","PAGEUP","PAGEDOWN","LEFT","RIGHT","UP","DOWN"}.Contains(key);
   if(!valid)throw new InvalidDataException("按键支持 A-Z、0、4-9、F1-F12、小键盘数字及常用导航键");
   if((key=="F4"&&alt)||(key=="DELETE"&&ctrl&&alt))throw new InvalidDataException("不允许使用 Alt+F4 或 Ctrl+Alt+Delete");
   if(new[]{"F5","F6","S","D","1","2","3"}.Contains(key))throw new InvalidDataException("该按键保留给程序的启动、停止或窗口控制功能");
   var canonical=new List<string>();if(ctrl)canonical.Add("CTRL");if(shift)canonical.Add("SHIFT");if(alt)canonical.Add("ALT");canonical.Add(key);
   return string.Join("+",canonical);
  }
  public static string Validate(Dictionary<string,string> d){foreach(var s in Specs){string v=d[s.Key];if(v.IndexOfAny(new[]{'\r','\n','\0'})>=0)return s.Label+" 含非法字符";if(s.Options!=null&&!s.Options.Contains(v))return s.Label+" 不在选项中";if(s.Bool&&v!="true"&&v!="false")return s.Label+" 必须为布尔值";if(s.Min.HasValue){double n;int i;if(!double.TryParse(v,NumberStyles.Float,C,out n)||double.IsNaN(n)||double.IsInfinity(n)||n<s.Min||n>s.Max||(s.Int&&!int.TryParse(v,NumberStyles.Integer,C,out i)))return s.Label+" 必须在 "+s.Min+" ～ "+s.Max+" 之间"+(s.Int?"，且为整数":"");}}if(d["puzzle_mode"]=="stages"){try{PuzzleJson.FromStages(d["puzzle_stages"],double.Parse(d["v3_scale_y"],C));}catch(Exception ex){return "多阶段轨迹："+ex.Message;}}if(d["backend"]!="openvino"&&d["ov_input"]!="fp32")return "FP16 输入选项仅支持 OpenVINO";if(d["dml_gpu_input"]=="true"&&(d["backend"]!="directml"||d["capture"]=="gdi"))return "DirectML GPU 直输实验需要 DirectML 后端及 WGC / DXGI 采集";if(d["ov_remote"]=="true"&&(d["backend"]!="openvino"||d["capture"]=="gdi"||d["ov_input"]!="fp32"))return "GPU 直通需要 WGC / DXGI、OpenVINO 和 FP32 输入";if(d["backend"]!="openvino"&&(d["ov_remote"]=="true"||d["ov_int8"]=="true"||Path.GetExtension(d["model"]).Equals(".xml",StringComparison.OrdinalIgnoreCase)))return "GPU 共享 / INT8 IR 需 OpenVINO 后端";var assignedHotkeys=new HashSet<string>(StringComparer.OrdinalIgnoreCase);for(int i=0;i<7;i++){string key="class"+i+"_hotkey";try{d[key]=NormalizeClassHotkey(d[key]);}catch(Exception ex){return "类别 "+i+" 快捷键："+ex.Message;}if(d[key]!=""){if(!assignedHotkeys.Add(d[key]))return "不同模型类别不能使用相同快捷键："+d[key];string assist=d["hotkey"].Trim();if(assist.StartsWith("key-",StringComparison.OrdinalIgnoreCase)){string assistKey;try{assistKey=NormalizeClassHotkey(assist.Substring(4));}catch{assistKey="";}if(assistKey!=""&&assistKey.Split('+').Last()==d[key].Split('+').Last())return "类别快捷键不能与设备输出快捷键使用同一个主按键："+d[key];}}}try{d["crosshair_sample_hotkey"]=NormalizeClassHotkey(d["crosshair_sample_hotkey"]);}catch(Exception ex){return "准星采样快捷键："+ex.Message;}if(d["crosshair_sample_hotkey"]!=""){if(!assignedHotkeys.Add(d["crosshair_sample_hotkey"]))return "准星采样快捷键与类别快捷键冲突："+d["crosshair_sample_hotkey"];string assist=d["hotkey"].Trim();if(assist.StartsWith("key-",StringComparison.OrdinalIgnoreCase)){string assistKey;try{assistKey=NormalizeClassHotkey(assist.Substring(4));}catch{assistKey="";}if(assistKey!=""&&assistKey.Split('+').Last()==d["crosshair_sample_hotkey"].Split('+').Last())return "准星采样快捷键不能与设备输出快捷键使用同一个主按键："+d["crosshair_sample_hotkey"];}}if(int.Parse(d["gpu_low"],C)>=int.Parse(d["gpu_high"],C))return "GPU 升档阈值必须小于降档阈值";if(int.Parse(d["crosshair_s_min"],C)>int.Parse(d["crosshair_s_max"],C)||int.Parse(d["crosshair_v_min"],C)>int.Parse(d["crosshair_v_max"],C))return "S/V 最小值不能大于最大值";return null;}
  public static void Atomic(string path,string value){AtomicBytes(path,new UTF8Encoding(false).GetBytes(value));}
  static void AtomicBytes(string path,byte[] value){Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(path)));string t=path+"."+Guid.NewGuid().ToString("N")+".tmp";try{File.WriteAllBytes(t,value);if(File.Exists(path))File.Replace(t,path,null);else File.Move(t,path);}finally{if(File.Exists(t))File.Delete(t);}}
  static string SerializeConfig(Dictionary<string,string> d){
   var data=new Dictionary<string,object>();
   foreach(var s in Specs)data[s.Key]=s.Bool?(object)(d[s.Key]=="true"):s.Int?(object)int.Parse(d[s.Key],C):d[s.Key];
   data["_dml_gpu_input_v403_migrated"]=true;
   data["_v410_b580_openvino_profile_migrated"]=true;
   return Json.Serialize(data);
  }
  public static void Save(string path,Dictionary<string,string> d){Atomic(path,SerializeConfig(d));}
  public static void SavePair(string config,string ini,Dictionary<string,string> d,int revision,string snapshotPath=null,string snapshot=null){
   var entries=new List<KeyValuePair<string,string>>();
   if(snapshotPath!=null){if(snapshot==null)throw new ArgumentNullException(nameof(snapshot));entries.Add(new KeyValuePair<string,string>(snapshotPath,snapshot));}
   entries.Add(new KeyValuePair<string,string>(config,SerializeConfig(d)));
   entries.Add(new KeyValuePair<string,string>(ini,Ini(d,revision)));
   var before=entries.Select(e=>File.Exists(e.Key)?File.ReadAllBytes(e.Key):null).ToArray();
   int written=0;
   try{for(;written<entries.Count;written++)Atomic(entries[written].Key,entries[written].Value);}
   catch(Exception original){
    var errors=new List<Exception>{original};
    for(int j=written-1;j>=0;j--)try{if(before[j]==null)File.Delete(entries[j].Key);else AtomicBytes(entries[j].Key,before[j]);}catch(Exception rollback){errors.Add(rollback);}
    if(errors.Count>1)throw new IOException("配置保存及回滚失败，请从备份恢复",new AggregateException(errors));
    throw;
   }
  }
  public static void ReliabilitySelfTest(){
   string root=Path.Combine(Path.GetTempPath(),"CSAssist-config-"+Guid.NewGuid().ToString("N"));Directory.CreateDirectory(root);
   try{
    var config=Path.Combine(root,"config.json");var ini=Path.Combine(root,"runtime.ini");var extra=Path.Combine(root,"snapshot.txt");var d=Defaults(root);
    for(int n=1;n<=100;n++){d["preview_fps"]=(n+1).ToString(C);SavePair(config,ini,d,n,extra,"snapshot-"+n);var loaded=Read(config,root);if(Specs.Any(k=>loaded[k.Key]!=d[k.Key])||!File.ReadAllText(ini).Contains("revision="+n+"\r\n")||File.ReadAllText(extra)!="snapshot-"+n)throw new Exception("configuration round trip "+n);}
    byte[] oldConfig=File.ReadAllBytes(config),oldExtra=File.ReadAllBytes(extra);var blocked=Path.Combine(root,"blocked.ini");Directory.CreateDirectory(blocked);d["preview_fps"]="12";bool rejected=false;
    try{SavePair(config,blocked,d,101,extra,"bad");}catch(IOException){rejected=true;}catch(UnauthorizedAccessException){rejected=true;}
    if(!rejected||!oldConfig.SequenceEqual(File.ReadAllBytes(config))||!oldExtra.SequenceEqual(File.ReadAllBytes(extra)))throw new Exception("configuration rollback");
    File.WriteAllText(config,"null");rejected=false;try{Read(config,root);}catch(InvalidDataException){rejected=true;}if(!rejected)throw new Exception("null configuration accepted");
   }finally{Directory.Delete(root,true);}
  }
  public static string Ini(Dictionary<string,string>d,int revision){var s=new StringBuilder();Action<string,string> put=(k,v)=>s.AppendLine(k+"="+v);Func<string,string> b=k=>d[k]=="true"?"1":"0";s.AppendLine("[global]");put("revision",revision.ToString(C));foreach(var k in new[]{"roi","idle_inference_fps","active_inference_fps"})put(k,d[k]);put("crosshair_enabled",b("crosshair_enabled"));s.AppendLine("[resource]");put("enabled",b("adaptive_gpu"));put("minimum_fps",d["adaptive_min_fps"]);put("high",d["gpu_high"]);put("low",d["gpu_low"]);s.AppendLine("[pid]");foreach(var k in new[]{"kp_x","ki_x","kd_x","kp_y","ki_y","kd_y","deadzone","max_move","smooth","derivative_filter_ms","latency_comp_ms","max_prediction_ms","max_lead_px","velocity_alpha","max_target_speed"})put(k,d[k]);put("min_confidence",d["confidence"]);put("direction_brake",b("direction_brake"));put("prediction_enabled",b("prediction_enabled"));foreach(var spec in Specs.Where(x=>x.Key.StartsWith("v3_")&&x.Key!="v3_latency_mode"))put(spec.Key,spec.Bool?b(spec.Key):d[spec.Key]);put("v3_auto_latency",d["v3_latency_mode"]=="auto"?"1":"0");s.AppendLine("[classes]");foreach(var spec in Specs.Where(x=>x.Key.StartsWith("class")))put(spec.Key,spec.Bool?b(spec.Key):d[spec.Key]);s.AppendLine("[crosshair]");put("mode",Array.IndexOf(new[]{"sampled-hsv","manual-hsv","manual-rgb"},d["crosshair_mode"]).ToString(C));foreach(var spec in Specs.Where(x=>x.Key.StartsWith("crosshair_")&&x.Key!="crosshair_mode"&&x.Key!="crosshair_enabled"))put(spec.Key.Substring(10),d[spec.Key]);return s.ToString();}
  public static void SelfTest(){var d=Defaults(Path.GetTempPath());if(d["backend"]!="openvino")throw new Exception("OpenVINO GPU default backend");if(d["requests"]!="2"||d["ov_async"]!="true"||d["ov_queue_throttle"]!="low")throw new Exception("V4.1 OpenVINO throughput defaults");if(d["dml_gpu_input"]!="false")throw new Exception("DML GPU input must be opt-in by default");if(Validate(d)!=null)throw new Exception("default validation");d["backend"]="directml";d["dml_gpu_input"]="true";if(Validate(d)!=null)throw new Exception("DML GPU input opt-in on DirectML/WGC");d["backend"]="openvino";if(Validate(d)==null)throw new Exception("DML GPU input must reject OpenVINO");d["backend"]="directml";d["capture"]="gdi";if(Validate(d)==null)throw new Exception("DML GPU input must reject GDI capture");d["capture"]="monitor";d["dml_gpu_input"]="false";foreach(var mode in new[]{"monitor","window","dxgi","gdi"}){d["capture"]=mode;if(Validate(d)!=null)throw new Exception("capture mode: "+mode);}d["capture"]="invalid";if(Validate(d)==null)throw new Exception("invalid capture mode accepted");d["capture"]="monitor";if(d["gpu_persistent_binding"]!="false")throw new Exception("persistent binding opt-in default");if(d["physical_motion_mask"]!="false"||d["ov_remote"]!="false")throw new Exception("opt-in defaults");if(d["gpu_sync"]!="auto"||d["dxgi_api"]!="auto"||d["remote_execution"]!="sync")throw new Exception("capture optimization defaults");d["remote_execution"]="callback";if(Validate(d)!=null)throw new Exception("remote callback option");d["remote_execution"]="invalid";if(Validate(d)==null)throw new Exception("invalid remote mode accepted");d["remote_execution"]="sync";if(d["async_wake"]!="split"||d["async_priority"]!="normal")throw new Exception("scheduling defaults");d["async_wake"]="legacy";d["async_priority"]="above-normal";if(Validate(d)!=null)throw new Exception("scheduling alternate options");d["async_wake"]="bad";if(Validate(d)==null)throw new Exception("invalid wake accepted");d["async_wake"]="split";d["async_priority"]="bad";if(Validate(d)==null)throw new Exception("invalid priority accepted");d["async_priority"]="normal";foreach(var v in new[]{"auto","fence","query"}){d["gpu_sync"]=v;if(Validate(d)!=null)throw new Exception("GPU sync option");}d["gpu_sync"]="invalid";if(Validate(d)==null)throw new Exception("invalid sync accepted");d["gpu_sync"]="auto";d["dxgi_api"]="legacy";if(Validate(d)!=null)throw new Exception("legacy DXGI option");d["dxgi_api"]="invalid";if(Validate(d)==null)throw new Exception("invalid DXGI API accepted");d["dxgi_api"]="auto";d["backend"]="openvino";d["ov_remote"]="true";foreach(var mode in new[]{"monitor","window","dxgi"}){d["capture"]=mode;if(Validate(d)!=null)throw new Exception("remote capture: "+mode);}d["capture"]="gdi";if(Validate(d)==null)throw new Exception("GDI remote rejected");d["capture"]="monitor";d["backend"]="directml";if(Validate(d)==null)throw new Exception("DML remote rejected");d["backend"]="openvino";d["ov_input"]="fp16";if(Validate(d)==null)throw new Exception("FP16 remote rejected");d["ov_input"]="fp32";d["ov_remote"]="false";if(d["makcu_pid_rate_hz"]!="100")throw new Exception("default host rate");d["makcu_pid_rate_hz"]="1000";if(Validate(d)!=null)throw new Exception("1000 Hz setting validation");d["makcu_pid_rate_hz"]="8000";if(Validate(d)==null)throw new Exception("unsupported host rate accepted");d["makcu_pid_rate_hz"]="100";if(d["v3_latency_mode"]!="auto"||d["v3_latency_ms"]!="50"||d["v3_downstream_latency_ms"]!="8"||!Ini(d,42).Contains("v3_downstream_latency_ms=8")||!Ini(d,42).Contains("v3_auto_latency=1")||Ini(d,42).Contains("v3_max_step="))throw new Exception("V2.1.4 V3 latency/max-step settings");d["class0_hotkey"]="ctrl+f1";d["class1_hotkey"]="SHIFT+F2";if(Validate(d)!=null||d["class0_hotkey"]!="CTRL+F1"||!Ini(d,42).Contains("class0_hotkey=CTRL+F1"))throw new Exception("class hotkey normalization / INI");d["class1_hotkey"]="CTRL+F1";if(Validate(d)==null)throw new Exception("duplicate class hotkey validation");d=Defaults(Path.GetTempPath());d["class0_hotkey"]="F5";if(Validate(d)==null)throw new Exception("reserved class hotkey validation");d=Defaults(Path.GetTempPath());d["crosshair_sample_hotkey"]="CTRL+F8";if(Validate(d)!=null||!Ini(d,42).Contains("sample_hotkey=CTRL+F8"))throw new Exception("crosshair sample hotkey normalization / INI");d["class0_hotkey"]="CTRL+F8";if(Validate(d)==null)throw new Exception("crosshair/class hotkey collision validation");d=Defaults(Path.GetTempPath());d["hotkey"]="key-f8";d["crosshair_sample_hotkey"]="CTRL+F8";if(Validate(d)==null)throw new Exception("crosshair/device hotkey main-key collision validation");d=Defaults(Path.GetTempPath());d["crosshair_sample_hotkey"]="";if(Validate(d)!=null||!Ini(d,42).Contains("sample_hotkey=\r\n"))throw new Exception("cleared crosshair sample hotkey validation");d=Defaults(Path.GetTempPath());d["hotkey"]="key-f1";d["class0_hotkey"]="CTRL+F1";if(Validate(d)==null)throw new Exception("assist/class hotkey collision validation");d=Defaults(Path.GetTempPath());if(d["idle_inference_fps"]!="180"||d["active_inference_fps"]!="180"||d["adaptive_gpu"]!="false")throw new Exception("180 FPS default pacing");if(d["ov_async"]!="true"||d["requests"]!="2"||d["ov_queue_priority"]!="medium"||d["ov_queue_throttle"]!="low")throw new Exception("V4.1 OpenVINO throughput/FP16 scheduling defaults");if(!Ini(d,42).Contains("sample_hotkey=F8")||!Ini(d,42).Contains("revision=42")||!Ini(d,42).Contains("search_radius=36"))throw new Exception("ini");string legacy=Path.Combine(Path.GetTempPath(),"csassist-v136-"+Guid.NewGuid().ToString("N")+".json");try{File.WriteAllText(legacy,Json.Serialize(new Dictionary<string,object>{{"idle_inference_fps",15},{"active_inference_fps",60},{"adaptive_gpu",true}}),Encoding.UTF8);var migrated=Read(legacy,Path.GetTempPath());if(migrated["idle_inference_fps"]!="180"||migrated["active_inference_fps"]!="180"||migrated["adaptive_gpu"]!="false")throw new Exception("legacy FPS default migration");}finally{if(File.Exists(legacy))File.Delete(legacy);}
   string legacyDml=Path.Combine(Path.GetTempPath(),"csassist-v402-dml-"+Guid.NewGuid().ToString("N")+".json");
   try{
    File.WriteAllText(legacyDml,Json.Serialize(new Dictionary<string,object>{{"dml_gpu_input",true}}),Encoding.UTF8);
    var migratedDml=Read(legacyDml,Path.GetTempPath());
    if(migratedDml["dml_gpu_input"]!="false")throw new Exception("V4.0.1 saved DML GPU-input opt-in must migrate to HOST baseline");
    migratedDml["dml_gpu_input"]="true";
    Save(legacyDml,migratedDml);
    var optedInDml=Read(legacyDml,Path.GetTempPath());
    if(optedInDml["dml_gpu_input"]!="true")throw new Exception("explicit DML GPU-input opt-in must persist after one-time migration");
   }finally{if(File.Exists(legacyDml))File.Delete(legacyDml);}
   string legacyV402=Path.Combine(Path.GetTempPath(),"csassist-v403-v402-"+Guid.NewGuid().ToString("N")+".json");
   try{
    File.WriteAllText(legacyV402,Json.Serialize(new Dictionary<string,object>{
     {"dml_gpu_input",true},{"_dml_gpu_input_v402_migrated",true}}),Encoding.UTF8);
    var migratedV402=Read(legacyV402,Path.GetTempPath());
    if(migratedV402["dml_gpu_input"]!="false")throw new Exception("V4.0.2 saved DML GPU-input opt-in must migrate to HOST in V4.0.3");
    Save(legacyV402,migratedV402);
    var hostV403=Read(legacyV402,Path.GetTempPath());
    if(hostV403["dml_gpu_input"]!="false")throw new Exception("V4.0.3 HOST migration must persist");
    hostV403["dml_gpu_input"]="true";
    Save(legacyV402,hostV403);
    if(Read(legacyV402,Path.GetTempPath())["dml_gpu_input"]!="true")throw new Exception("explicit DML GPU-input opt-in must persist after V4.0.3 migration");
   }finally{if(File.Exists(legacyV402))File.Delete(legacyV402);}
   string legacyV403Profile=Path.Combine(Path.GetTempPath(),"csassist-v410-profile-"+Guid.NewGuid().ToString("N")+".json");
   try{
    File.WriteAllText(legacyV403Profile,Json.Serialize(new Dictionary<string,object>{
     {"backend","directml"},{"dml_gpu_input",false},{"requests",1},{"ov_async",false},
     {"ov_remote",false},{"ov_int8",false},{"ov_input","fp32"},
     {"ov_queue_priority","medium"},{"ov_queue_throttle","medium"},
     {"_dml_gpu_input_v403_migrated",true}}),Encoding.UTF8);
    var migratedProfile=Read(legacyV403Profile,Path.GetTempPath());
    if(migratedProfile["backend"]!="openvino"||migratedProfile["requests"]!="2"||
       migratedProfile["ov_async"]!="true"||migratedProfile["ov_queue_throttle"]!="low")
       throw new Exception("V4.0.3 untouched DirectML defaults must migrate to V4.1 OpenVINO throughput");
    Save(legacyV403Profile,migratedProfile);
    var persistedProfile=Read(legacyV403Profile,Path.GetTempPath());
    if(persistedProfile["backend"]!="openvino"||persistedProfile["requests"]!="2"||persistedProfile["ov_async"]!="true")
       throw new Exception("V4.1 OpenVINO throughput migration must persist");
   }finally{if(File.Exists(legacyV403Profile))File.Delete(legacyV403Profile);}
   string explicitDmlProfile=Path.Combine(Path.GetTempPath(),"csassist-v410-explicit-dml-"+Guid.NewGuid().ToString("N")+".json");
   try{
    File.WriteAllText(explicitDmlProfile,Json.Serialize(new Dictionary<string,object>{
     {"backend","directml"},{"dml_gpu_input",true},{"requests",1},{"ov_async",false},
     {"ov_remote",false},{"ov_int8",false},{"ov_input","fp32"},
     {"ov_queue_priority","medium"},{"ov_queue_throttle","medium"},
     {"_dml_gpu_input_v403_migrated",true}}),Encoding.UTF8);
    var explicitDml=Read(explicitDmlProfile,Path.GetTempPath());
    if(explicitDml["backend"]!="directml"||explicitDml["dml_gpu_input"]!="true")
       throw new Exception("Explicit DirectML GPU-input experiment must remain selectable");
   }finally{if(File.Exists(explicitDmlProfile))File.Delete(explicitDmlProfile);}
   d["gpu_low"]="95";if(Validate(d)==null)throw new Exception("GPU threshold validation");d["gpu_low"]="65";d["idle_inference_fps"]="1.5";if(Validate(d)==null)throw new Exception("integer validation");}
 }
}
