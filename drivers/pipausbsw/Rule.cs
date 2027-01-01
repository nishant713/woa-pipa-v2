// pipa: when does the USB-C port act as a device (tablet plugged into a PC) and when as a host (mouse, stick, hub)?
// Decision only, no Windows calls: tested in tests/Test.cs. C# 5.
using System;
namespace PipaUsb {
public interface IMachine {
    uint State { get; }                 // pipausbc.sys: see the bits below
    bool UsbDevicesPresent { get; }     // something is already connected to the tablet as host
    bool UserReady { get; }             // someone is signed in, so file access can run
    bool ToDevice();                    // role switch + file access program; false: did not work
    void ToHost();
    bool PcSignal(bool on);             // tell the controller a PC is there
    bool PcAnswered { get; }            // the PC has set the tablet up
    void Log(string s);
}
public class Rule {
    public const uint OK = 1, Attached = 2, NeedsPower = 4, Outside = 8, TypeDone = 16;
    public const int Steady = 3000, Answer = 10000, Gone = 1500;
    readonly IMachine m; long since = -1, goneAt = -1, signalAt; bool device, signal, answered, given;
    public bool IsDevice { get { return device; } }
    public Rule(IMachine x) { m = x; }
    static bool Supply(uint s) { return (s & (Attached | NeedsPower | Outside)) == (Attached | Outside); }
    // 01 PC port, 04 PC charging port, 10 no data lines seen (a plug pushed in slowly looks like that)
    static bool MaybePc(uint s) { return Supply(s) && (s & TypeDone) != 0 && ((s >> 8) & 0x15) != 0; }
    // Called on every change and at least when asked to; returns ms until the next needed call, -1: only on a change.
    public int Step(long now) {
        uint s = m.State;
        if ((s & OK) == 0) return 1000;                                     // registers unreadable: change nothing
        if (!device) {
            if (!Supply(s)) { since = -1; given = false; return -1; }
            if (given || (s & TypeDone) != 0 && !MaybePc(s)) return -1;    // a charger, or this plug was tried already
            if (since < 0) { since = now; return Steady; }
            if ((s & TypeDone) == 0) { if (now - since > 20000) return -1; return 1000; }
            if (now - since < Steady) return (int)(Steady - (now - since));
            if (m.UsbDevicesPresent) { m.Log("powered hub or dock with devices: staying host"); given = true; return -1; }
            if (!m.UserReady) return 5000;
            m.Log("PC port (type " + ((s >> 8) & 0xFF).ToString("X2") + "): switching to device mode");
            device = true; signal = answered = false; goneAt = -1; signalAt = now;
            if (!m.ToDevice()) { Back("device mode did not start"); given = true; return -1; }
            return 0;
        }
        if (!Supply(s)) {
            if (goneAt < 0) { goneAt = now; return Gone; }
            if (now - goneAt < Gone) return (int)(Gone - (now - goneAt));
            Back("unplugged"); since = -1; given = false; return 0;
        }
        goneAt = -1;
        if (!signal) {
            if (m.PcSignal(true)) { signal = true; signalAt = now; }
            else if (now - signalAt > Answer) { Back("controller not ready"); given = true; return -1; }
            return 500;
        }
        if (!answered) {
            if (m.PcAnswered) { answered = true; m.Log("connected to the PC"); return -1; }
            if (now - signalAt > Answer) { Back("no PC answered"); given = true; return -1; }
            return 500;
        }
        return -1;
    }
    void Back(string why) { m.Log(why + ": back to host mode"); if (signal) m.PcSignal(false); device = signal = answered = false; m.ToHost(); }
    public void Stop() { if (device) Back("stopping"); }
}}
