// pipa: switches the USB-C port between host and device mode (Rule.cs decides). Runs as SYSTEM from the startup task
// pipa_usb_switch, needs pipausbc.sys 4. Log: C:\Windows\pipa-usbsw.log. Parameters under Services\pipausbc\Parameters: AutoRole (1).
using System; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Security.AccessControl; using System.Security.Principal; using System.Text; using System.Threading; using Microsoft.Win32;
namespace PipaUsb {
class Machine : IMachine {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CreateFileW(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(IntPtr h, uint c, ref long i, int il, ref long o, int ol, out int r, IntPtr ov);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_ID_List_SizeW(out int len, string filter, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_ID_ListW(string filter, char[] buf, int len, uint flags);
    const string Ctl = "ACPI\\QCOM2597\\0", Task = "pipa_mtp";
    static uint Code(uint f) { return (0x22u << 16) | (2u << 14) | (f << 2); }
    IntPtr h = new IntPtr(-1); public readonly AutoResetEvent Change = new AutoResetEvent(false); readonly EventWaitHandle ready, connected;
    public Machine() { ready = Shared("Global\\pipamtp_ready"); connected = Shared("Global\\pipamtp_connected"); }
    static EventWaitHandle Shared(string n) {                          // file access runs as the user and reports back here
        EventWaitHandleSecurity s = new EventWaitHandleSecurity(); s.AddAccessRule(new EventWaitHandleAccessRule(new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null), EventWaitHandleRights.FullControl, AccessControlType.Allow));
        s.AddAccessRule(new EventWaitHandleAccessRule(new SecurityIdentifier(WellKnownSidType.InteractiveSid, null), EventWaitHandleRights.Modify | EventWaitHandleRights.Synchronize, AccessControlType.Allow));
        bool made; return new EventWaitHandle(false, EventResetMode.ManualReset, n, out made, s); }
    int Io(uint f, long i, int il, out long o, int ol) { int r; o = 0; return DeviceIoControl(h, Code(f), ref i, il, ref o, ol, out r, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error(); }
    public bool Open() {
        h = CreateFileW("\\\\.\\pipausbc", 0xC0000000, 0, IntPtr.Zero, 3, 0, IntPtr.Zero); if (h == new IntPtr(-1)) return false;
        long o; int e = Io(0x802, Change.SafeWaitHandle.DangerousGetHandle().ToInt64(), 8, out o, 0); if (e != 0) { Log("event error " + e); CloseHandle(h); return false; } return true; }
    public uint State { get { long o; return Io(0x801, 0, 0, out o, 4) == 0 ? (uint)o : 0; } }
    public bool PcSignal(bool on) { long o; int e = Io(0x803, on ? 1 : 0, 4, out o, 0); if (e != 0) Log("PC signal " + on + " error " + e); return e == 0; }
    public bool PcAnswered { get { return connected.WaitOne(0); } }
    public bool UsbDevicesPresent { get { int n; if (CM_Get_Device_ID_List_SizeW(out n, "USB", 0x101) != 0 || n < 2) return false; char[] b = new char[n]; if (CM_Get_Device_ID_ListW("USB", b, n, 0x101) != 0) return false;
        foreach (string s in new string(b).Split(new char[] { '\0' })) if (s.Length > 0 && !s.StartsWith("USB\\ROOT", StringComparison.OrdinalIgnoreCase)) return true; return false; } }
    public bool UserReady { get { foreach (Process p in Process.GetProcessesByName("explorer")) { try { if (p.SessionId > 0) return true; } catch (Exception) { } } return false; } }
    void Role(int v) { using (RegistryKey k = Registry.LocalMachine.OpenSubKey("SYSTEM\\CurrentControlSet\\Enum\\" + Ctl + "\\Device Parameters", true)) k.SetValue("RoleSwitchMode", v, RegistryValueKind.DWord); }
    int Run(string exe, string args, int ms) { ProcessStartInfo i = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, exe), args); i.UseShellExecute = false; i.CreateNoWindow = true;
        using (Process p = Process.Start(i)) { if (!p.WaitForExit(ms)) { Log(exe + " " + args + ": no end after " + ms + " ms"); return -1; } return p.ExitCode; } }
    // The setting goes back to host at once: the running controller keeps its role, a restart always starts as host.
    bool Restart(int role) { int e; Role(role); try { e = Run("pnputil.exe", "/restart-device \"" + Ctl + "\"", 30000); } finally { Role(1); } if (e != 0) Log("controller restart as " + (role == 2 ? "device" : "host") + ": code " + e); return e == 0; }
    void EndFiles() { Run("schtasks.exe", "/end /tn " + Task, 10000); foreach (Process p in Process.GetProcessesByName("pipamtp")) { try { p.Kill(); p.WaitForExit(2000); } catch (Exception) { } } }
    public bool ToDevice() { try { EndFiles(); ready.Reset(); connected.Reset(); if (!Restart(2)) return false; int e = Run("schtasks.exe", "/run /tn " + Task, 10000); if (e != 0) { Log("file access task: code " + e); return false; }
        if (ready.WaitOne(15000)) return true; Log("file access did not get ready"); } catch (Exception e) { Log("device: " + e.Message); } return false; }
    public void ToHost() { try { EndFiles(); } catch (Exception e) { Log("host: " + e.Message); } try { if (!Restart(1)) { Thread.Sleep(2000); Restart(1); } } catch (Exception e) { Log("host: " + e.Message); } }
    static readonly string P = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "pipa-usbsw.log");
    public void Log(string s) { try { FileInfo f = new FileInfo(P); if (f.Exists && f.Length > 200000) f.Delete(); File.AppendAllText(P, DateTime.Now.ToString("MM-dd HH:mm:ss.fff ") + s + "\r\n"); } catch (Exception) { } }
}
static class Program {
    static bool Auto() { using (RegistryKey k = Registry.LocalMachine.OpenSubKey("SYSTEM\\CurrentControlSet\\Services\\pipausbc\\Parameters")) { object v = k == null ? null : k.GetValue("AutoRole"); return !(v is int) || (int)v != 0; } }
    static int Main() { bool first; using (Mutex x = new Mutex(true, "Global\\pipausbsw", out first)) { if (!first) return 1;
        Machine m = new Machine(); if (!Auto()) { m.Log("AutoRole is 0, not running"); return 0; }
        for (int i = 0; !m.Open(); i++) { if (i == 60) { m.Log("pipausbc 4 is not running"); return 2; } Thread.Sleep(5000); }
        m.Log("start, state " + m.State.ToString("X")); Rule r = new Rule(m); Stopwatch t = Stopwatch.StartNew();
        while (true) { int d; try { d = r.Step(t.ElapsedMilliseconds); } catch (Exception e) { m.Log("step: " + e); d = 5000; } if (d != 0) m.Change.WaitOne(d); } } }
}}
