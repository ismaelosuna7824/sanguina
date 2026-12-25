using System; using System.Collections.Generic; using System.Diagnostics; using System.Globalization; using System.IO; using System.Linq; using System.Management; using System.Runtime.InteropServices; using System.Text; using System.Threading;
// Runs a wallpaper program and measures it with all its helper processes. See measure.ps1.
public static class Measure {
  [DllImport("ntdll")] static extern int NtQuerySystemInformation(int c, IntPtr b, int n, out int need);
  class P { public int pid, parent; public string name; public long commit, pws, ws, cpu, cyc, sw; }
  static Dictionary<int,P> Snap() {
    int n = 1<<22, need; IntPtr b = Marshal.AllocHGlobal(n);
    while (NtQuerySystemInformation(5, b, n, out need) != 0) { Marshal.FreeHGlobal(b); n = need + 65536; b = Marshal.AllocHGlobal(n); }
    var r = new Dictionary<int,P>(); IntPtr p = b;
    for (;;) {
      var x = new P { pws=Marshal.ReadInt64(p,8), cyc=Marshal.ReadInt64(p,24), cpu=Marshal.ReadInt64(p,40)+Marshal.ReadInt64(p,48), pid=(int)Marshal.ReadInt64(p,80), parent=(int)Marshal.ReadInt64(p,88), ws=Marshal.ReadInt64(p,144), commit=Marshal.ReadInt64(p,200) };
      int len = Marshal.ReadInt16(p,56); IntPtr nm = Marshal.ReadIntPtr(p,64); x.name = nm==IntPtr.Zero ? "" : Marshal.PtrToStringUni(nm, len/2);
      int t = Marshal.ReadInt32(p,4); for (int i=0;i<t;i++) x.sw += (uint)Marshal.ReadInt32(p, 256+80*i+64);
      r[x.pid]=x; int next = Marshal.ReadInt32(p,0); if (next==0) break; p = IntPtr.Add(p,next);
    }
    Marshal.FreeHGlobal(b); return r;
  }
  static List<P> Tree(Dictionary<int,P> s, int root) {
    var o = new List<P>(); var q = new Queue<int>(); q.Enqueue(root); var seen = new HashSet<int>();
    while (q.Count>0) { int i=q.Dequeue(); if (!seen.Add(i) || !s.ContainsKey(i)) continue; if (s[i].name!="conhost.exe") o.Add(s[i]); foreach (var c in s.Values) if (c.parent==i) q.Enqueue(c.pid); }
    return o;
  }
  // GPU running time by engine and memory, by process, in 100 ns and bytes.
  static Dictionary<string,double> Gpu(ICollection<int> pids) {
    var o = new Dictionary<string,double>();
    using (var s = new ManagementObjectSearcher("select Name,RunningTime from Win32_PerfRawData_GPUPerformanceCounters_GPUEngine"))
      foreach (ManagementObject m in s.Get()) { string k=(string)m["Name"]; int pid=int.Parse(k.Split('_')[1]); if (!pids.Contains(pid)) continue; string e=k.Substring(k.IndexOf("engtype_")+8); double v; o.TryGetValue(e,out v); o[e]=v+Convert.ToDouble(m["RunningTime"]); }
    using (var s = new ManagementObjectSearcher("select Name,DedicatedUsage,SharedUsage from Win32_PerfRawData_GPUPerformanceCounters_GPUProcessMemory"))
      foreach (ManagementObject m in s.Get()) { string k=(string)m["Name"]; int pid=int.Parse(k.Split('_')[1]); if (!pids.Contains(pid)) continue; double v; o.TryGetValue("ded",out v); o["ded"]=v+Convert.ToDouble(m["DedicatedUsage"]); o.TryGetValue("sha",out v); o["sha"]=v+Convert.ToDouble(m["SharedUsage"]); }
    return o;
  }
  // What the driver of the graphics card says of all that runs on it: energy since it started, in mJ, and how busy it is.
  [DllImport("nvml")] static extern int nvmlInit_v2();
  [DllImport("nvml")] static extern int nvmlDeviceGetHandleByIndex_v2(uint i, out IntPtr d);
  [DllImport("nvml")] static extern int nvmlDeviceGetTotalEnergyConsumption(IntPtr d, out ulong mj);
  [StructLayout(LayoutKind.Sequential)] struct Use { public uint gpu, memory; }
  [DllImport("nvml")] static extern int nvmlDeviceGetUtilizationRates(IntPtr d, out Use u);
  [DllImport("nvml")] static extern int nvmlDeviceGetClockInfo(IntPtr d, int kind, out uint mhz);
  // Average watts of the card and of the processor, clock, and millions of clocks per second in which the card worked.
  static double[] Meter(int secs) {
    IntPtr d; nvmlInit_v2(); nvmlDeviceGetHandleByIndex_v2(0, out d); ulong a, b; Use u; uint m; double ck=0, busy=0; int n=0;
    PerformanceCounter cpu=null; try { cpu=new PerformanceCounter("Energy Meter","Power","RAPL_Package0_PKG",true); cpu.NextValue(); } catch {}
    var w=Stopwatch.StartNew(); nvmlDeviceGetTotalEnergyConsumption(d, out a);
    while (w.ElapsedMilliseconds < secs*1000) { Thread.Sleep(100); nvmlDeviceGetUtilizationRates(d, out u); nvmlDeviceGetClockInfo(d, 0, out m); ck+=m; busy+=m*u.gpu/100.0; n++; }
    nvmlDeviceGetTotalEnergyConsumption(d, out b); return new[] { (b-a)/1000.0/w.Elapsed.TotalSeconds, cpu==null?0:cpu.NextValue()/1000, ck/n, busy/n };
  }
  // The same without a wallpaper.
  public static string Nothing(string label, int secs) { var p=Snap().Values.First(x=>x.name=="dwm.exe").pid; var one=new HashSet<int>{p}; var g0=Gpu(one); var s0=Snap()[p]; var w=Stopwatch.StartNew(); var m=Meter(secs); double dt=w.Elapsed.TotalSeconds; var s1=Snap()[p]; var g1=Gpu(one);
    return string.Format(CultureInfo.InvariantCulture,"{0},ok,0,0,0,0,0,0,0,0,0,0,0,0,{1:0.00},{2:0.00},{3:0.0},0,0,0,{4:0},{5:0.0},{6:0.0},{7:0.0}", label, (Get(g1,"3D")-Get(g0,"3D"))/1e5/dt, (s1.cpu-s0.cpu)/1e5/dt, m[0], m[2], (s1.cyc-s0.cyc)/1e6/dt, m[1], m[3]); }
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32")] static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32")] static extern bool EnumChildWindows(IntPtr h, EnumProc p, IntPtr l);
  [DllImport("user32")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32")] static extern int GetWindowThreadProcessId(IntPtr h, out int pid);
  // Ours shows its window with the first frame in it.
  static bool Shown(int pid) { bool yes=false; EnumProc c=(h,l)=>{ int q; GetWindowThreadProcessId(h,out q); if (q==pid && IsWindowVisible(h)) yes=true; return !yes; }; EnumWindows((h,l)=>{ EnumChildWindows(h,c,IntPtr.Zero); return !yes; }, IntPtr.Zero); return yes; }
  [StructLayout(LayoutKind.Sequential)] struct R { public int l,t,r,b; }
  [DllImport("user32")] static extern bool GetWindowRect(IntPtr h, out R r);
  // Pixels of the desktop that the windows of a process cover.
  static double Area(ICollection<int> pids) { var seen=new HashSet<string>(); double a=0; EnumProc c=(h,l)=>{ int q; R r; GetWindowThreadProcessId(h,out q); if (pids.Contains(q) && IsWindowVisible(h) && GetWindowRect(h,out r) && r.r-r.l>400 && seen.Add(r.l+","+r.t)) a+=(double)(r.r-r.l)*(r.b-r.t); return true; }; EnumWindows((h,l)=>{ EnumChildWindows(h,c,IntPtr.Zero); return true; }, IntPtr.Zero); return a/1e6; }
  static double Get(Dictionary<string,double> d, string k) { double v; d.TryGetValue(k,out v); return v; }
  public static string One(string label, string exe, string args, int settle, int secs, bool ours) {
    CultureInfo.DefaultThreadCurrentCulture = CultureInfo.InvariantCulture; Thread.CurrentThread.CurrentCulture = CultureInfo.InvariantCulture;
    string ev = "measure-"+Guid.NewGuid().ToString("N"); var ready = new EventWaitHandle(false, EventResetMode.ManualReset, ev);
    var i = new ProcessStartInfo(exe, args + (ours ? "" : " --ready-event "+ev)) { UseShellExecute=false, CreateNoWindow=true, RedirectStandardError=true, RedirectStandardOutput=true, WorkingDirectory=Path.GetDirectoryName(exe) };
    var err = new StringBuilder(); var w = Stopwatch.StartNew(); var p = new Process { StartInfo=i }; double first=-1;
    DataReceivedEventHandler h = (a,e) => { if (e.Data==null) return; lock(err) err.AppendLine(e.Data); };
    p.ErrorDataReceived+=h; p.OutputDataReceived+=h; p.Start(); p.BeginErrorReadLine(); p.BeginOutputReadLine();
    if (ours) { while (w.ElapsedMilliseconds<20000 && !Shown(p.Id)) Thread.Sleep(2); if (w.ElapsedMilliseconds<20000) ready.Set(); }
    if (ready.WaitOne(ours?0:20000)) first=w.Elapsed.TotalMilliseconds;
    Thread.Sleep(settle*1000);
    var s0=Snap(); var t0=Tree(s0,p.Id); if (t0.Count==0 || p.HasExited) return label+",ended,"+err.ToString().Replace("\r"," ").Replace("\n"," ");
    var ids=new HashSet<int>(t0.Select(x=>x.pid)); int dwm=s0.Values.Where(x=>x.name=="dwm.exe").Select(x=>x.pid).FirstOrDefault(); var dw=new HashSet<int>{dwm};
    var g0=Gpu(ids); var d0=Gpu(dw); s0=Snap(); t0=Tree(s0,p.Id); w.Restart();
    var m=Meter(secs); double dt=w.Elapsed.TotalSeconds; var s1=Snap(); var t1=Tree(s1,p.Id);
    var g1=Gpu(ids); var d1=Gpu(dw); double gt=w.Elapsed.TotalSeconds;
    Func<List<P>,Func<P,long>,double> sum=(l,f)=>l.Sum(x=>(double)f(x)); double mb=1048576;
    double area=Area(ids);
    double other = s1.Values.Where(x=>x.pid!=0 && !ids.Contains(x.pid) && s0.ContainsKey(x.pid)).Sum(x=>(double)(x.cpu-s0[x.pid].cpu))/1e5/dt;
    string r=string.Format(CultureInfo.InvariantCulture,"{0},ok,{1:0},{2:0.0},{3:0.0},{4:0.0},{5:0.0},{6:0.0},{7:0.00},{8:0.0},{9:0},{10:0.00},{11:0.00},{12:0.00},{13:0.00},{14:0.00},{15:0.0},{16:0.0},{17},{18:0.00},{19:0},{20:0.0},{21:0.0},{22:0.0}", label, first,
      sum(t1,x=>x.commit)/mb, sum(t1,x=>x.pws)/mb, sum(t1,x=>x.ws)/mb, Get(g1,"ded")/mb, Get(g1,"sha")/mb, (sum(t1,x=>x.cpu)-sum(t0,x=>x.cpu))/1e5/dt, (sum(t1,x=>x.cyc)-sum(t0,x=>x.cyc))/1e6/dt, (sum(t1,x=>x.sw)-sum(t0,x=>x.sw))/dt,
      (Get(g1,"3D")-Get(g0,"3D"))/1e5/gt, (Get(g1,"VideoDecode")-Get(g0,"VideoDecode"))/1e5/gt, (Get(g1,"Copy")-Get(g0,"Copy"))/1e5/gt, (Get(d1,"3D")-Get(d0,"3D"))/1e5/gt, (double)(s1[dwm].cpu-s0[dwm].cpu)/1e5/dt, m[0], other, t1.Count, area, m[2], (double)(s1[dwm].cyc-s0[dwm].cyc)/1e6/dt, m[1], m[3]);
    foreach (var x in t1.AsEnumerable().Reverse()) try { Process.GetProcessById(x.pid).Kill(); } catch {}
    p.WaitForExit(5000); return r;
  }
}
