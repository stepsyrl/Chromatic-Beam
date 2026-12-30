// Sends a Game Boy game to the paired Chromatic over Bluetooth. The Chromatic keeps it on its ESP32, checks it and then puts it on the cartridge by itself.
//   add   to "Its name"   for a console with another name than "Chromatic"
//   bt_send send game.gbc      bt_send check      bt_send plan game.gbc out.txt      bt_send pretend game.gbc [fault]
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Threading;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.GenericAttributeProfile;
using Windows.Devices.Enumeration;
using Windows.Devices.Radios;
using Windows.Foundation;
using Windows.Storage.Streams;

class Stop : Exception { public Stop(string m) : base(m) { } }          // no use trying again
class Lost : Exception { public Lost(string m) : base(m) { } }          // connect again and carry on

interface ILink : IDisposable
{
    void Open(); bool Write(byte[] m); byte[] Read();       // Write: false when the Chromatic is still busy saving
    bool Quick { get; }                                     // it has the newer firmware: Push and Map work
    void Push(byte[] m); byte[] Map();                      // Push doesn't wait for an answer, so look at the status now and then
}

class Radio1 : ILink
{
    static readonly Guid Service = new Guid("434d0000-206e-3da1-8f4b-42771e5c9a01"), Rx = new Guid("434d0001-206e-3da1-8f4b-42771e5c9a01"), St = new Guid("434d0002-206e-3da1-8f4b-42771e5c9a01"), Mp = new Guid("434d0003-206e-3da1-8f4b-42771e5c9a01");
    BluetoothLEDevice dev; GattDeviceService svc; GattCharacteristic rx, st, mp; IDisposable fast;
    [System.Runtime.InteropServices.DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint ms);   // or every Sleep(1) lasts 15 ms

    public static T Get<T>(IAsyncOperation<T> op)
    {
        System.Diagnostics.Stopwatch w = System.Diagnostics.Stopwatch.StartNew();
        while (op.Status == AsyncStatus.Started)
        {
            if (w.ElapsedMilliseconds > 30000) { op.Cancel(); throw new Lost("no answer in time"); }
            Thread.Sleep(1);
        }
        if (op.Status != AsyncStatus.Completed) throw new Lost(op.ErrorCode != null ? op.ErrorCode.Message : "Windows cancelled it");
        return op.GetResults();
    }
    public static string Who = "Chromatic";       // which console: every one has its own name
    static IBuffer Pack(byte[] m) { DataWriter w = new DataWriter(); w.WriteBytes(m); return w.DetachBuffer(); }
    static byte[] Unpack(IBuffer b) { byte[] d = new byte[b.Length]; DataReader.FromBuffer(b).ReadBytes(d); return d; }
    public static bool SelfTest() { byte[] m = Enumerable.Range(0, 241).Select(x => (byte)x).ToArray(); return Unpack(Pack(m)).SequenceEqual(m); }
    public static List<DeviceInformation> Paired()
    {
        return Get(DeviceInformation.FindAllAsync(BluetoothLEDevice.GetDeviceSelectorFromPairingState(true))).Where(d => d.Name == Who).ToList();
    }
    public static void CheckPc()
    {
        BluetoothAdapter a = Get(BluetoothAdapter.GetDefaultAsync());
        if (a == null || !a.IsLowEnergySupported) throw new Stop("this PC has no Bluetooth that can do this");
        if (Get(a.GetRadioAsync()).State != RadioState.On) throw new Stop("Bluetooth is off on this PC");
    }
    public void Open()
    {
        CheckPc();
        List<DeviceInformation> found = Paired();
        if (found.Count == 0) throw new Stop("\"" + Who + "\" isn't paired with this PC. On that Chromatic: SYSTEM > BLUETOOTH > A, then add it in Windows' Bluetooth settings");
        if (found.Count > 1) throw new Stop("more than one \"" + Who + "\" is paired. Remove the others in Windows' Bluetooth settings");
        dev = Get(BluetoothLEDevice.FromIdAsync(found[0].Id));
        if (dev == null) throw new Lost("Windows can't open the Chromatic");
        // asking for ours alone fails on some PCs (0x80070016), so look through all of them
        GattDeviceServicesResult s = Get(dev.GetGattServicesAsync(BluetoothCacheMode.Uncached));
        if (s.Status == GattCommunicationStatus.Unreachable) throw new Lost("can't reach the Chromatic. Is Bluetooth ON in its SYSTEM menu?");
        if (s.Status != GattCommunicationStatus.Success) throw new Lost("the Chromatic answered: " + s.Status);
        foreach (GattDeviceService x in s.Services) if (x.Uuid == Service) svc = x; else x.Dispose();
        if (svc == null) throw new Stop("this Chromatic doesn't have our Bluetooth firmware");
        // After a firmware change Windows can refuse the new list until the Chromatic is paired again. The list it remembers still works.
        GattCharacteristicsResult c; bool remembered = false;
        try { c = Get(svc.GetCharacteristicsAsync(BluetoothCacheMode.Uncached)); }
        catch (Lost) { c = Get(svc.GetCharacteristicsAsync(BluetoothCacheMode.Cached)); remembered = true; }
        if (remembered && !told) { told = true; Console.WriteLine("  Windows only knows this Chromatic's older firmware, so sending is a bit slower. Pairing it again gives full speed."); }
        if (c.Status != GattCommunicationStatus.Success) throw new Lost("lost it while looking around: " + c.Status);
        rx = Find(c, Rx); st = Find(c, St); mp = c.Characteristics.Any(x => x.Uuid == Mp) ? Find(c, Mp) : null;
        if (Hurry) Faster();
    }
    public static bool Hurry = true; static bool told;
    // Windows talks to the Chromatic only now and then to save power. Windows 11 can be asked to do it far more often.
    // Without it everything still works, only slower.
    public string Faster()
    {
        try { return Ask11(); } catch (Exception e) { return "not possible on this PC (" + e.GetType().Name + ")"; }
    }
    [System.Runtime.CompilerServices.MethodImpl(System.Runtime.CompilerServices.MethodImplOptions.NoInlining)]
    string Ask11()
    {
        BluetoothLEPreferredConnectionParametersRequest q = dev.RequestPreferredConnectionParameters(BluetoothLEPreferredConnectionParameters.ThroughputOptimized);
        fast = q; return q.Status.ToString();           // Windows goes back to slow when this is disposed
    }
    [System.Runtime.CompilerServices.MethodImpl(System.Runtime.CompilerServices.MethodImplOptions.NoInlining)]
    public string Interval() { return (dev.GetConnectionParameters().ConnectionInterval * 1.25) + " ms"; }
    static GattCharacteristic Find(GattCharacteristicsResult r, Guid id)
    {
        GattCharacteristic c = r.Characteristics.FirstOrDefault(x => x.Uuid == id);
        if (c == null) throw new Stop("this Chromatic has a different Bluetooth firmware");
        c.ProtectionLevel = GattProtectionLevel.EncryptionAndAuthenticationRequired;
        return c;
    }
    static void Judge(GattCommunicationStatus s, byte? error)
    {
        if (s == GattCommunicationStatus.Success) return;
        // Right after connecting the link may not be encrypted yet, so this can pass by itself
        if (s == GattCommunicationStatus.AccessDenied || error == 0x05 || error == 0x0F) throw new Lost("the pairing isn't accepted. If this keeps happening: remove Chromatic in Windows' Bluetooth settings and pair it again with the BLUETOOTH page open");
        throw new Lost("the Chromatic stopped answering (" + s + (error.HasValue ? " " + error.Value.ToString("X2") : "") + ")");
    }
    public bool Write(byte[] m)
    {
        GattWriteResult r = Get(rx.WriteValueWithResultAsync(Pack(m), GattWriteOption.WriteWithResponse));
        if (r.Status == GattCommunicationStatus.ProtocolError && r.ProtocolError == 0x11) return false;
        Judge(r.Status, r.ProtocolError); return true;
    }
    public byte[] Read() { return Read(st); }
    static byte[] Read(GattCharacteristic c)
    {
        GattReadResult r = Get(c.ReadValueAsync(BluetoothCacheMode.Uncached));
        Judge(r.Status, r.ProtocolError); return Unpack(r.Value);
    }
    public bool Quick { get { return mp != null && (rx.CharacteristicProperties & GattCharacteristicProperties.WriteWithoutResponse) != 0; } }
    public void Push(byte[] m) { GattWriteResult r = Get(rx.WriteValueWithResultAsync(Pack(m), GattWriteOption.WriteWithoutResponse)); Judge(r.Status, r.ProtocolError); }
    public byte[] Map() { return Read(mp); }
    public void Dispose() { if (fast != null) fast.Dispose(); fast = null; if (svc != null) svc.Dispose(); if (dev != null) dev.Dispose(); svc = null; dev = null; }
}

// The ESP32's rules (bt_port.c + game_store.c), without the radio.
class Pretend : ILink
{
    public string Fault = ""; public byte[] Flash = new byte[0x200000]; public int Opens, Writes, BusyAnswers, Swallowed;
    int cart, cartError, pct, asks; public int Written, Pushes, Sent; int known; bool[] have = new bool[512]; bool liar;
    public static bool NoList; public bool Quick { get { return !NoList && Fault != "oldbluetooth" && Fault != "oldfirmware"; } }
    public void Push(byte[] m) { Pushes++; for (int i = 0; i < 50; i++) if (Write(m)) return; }
    public byte[] Map() { Up(); Work(); byte[] b = new byte[66]; b[0] = (byte)(state == 1 && known != 0 && known == size / 4096 ? 1 : 0); for (int i = 0; i < 512; i++) if (have[i]) b[2 + i / 8] |= (byte)(1 << (i % 8)); return b; }
    void Skip() { while (got < size && got % 4096 == 0 && have[got / 4096]) got += 4096; }
    int state, error, size, got, dropAt = 300; byte[] hash; Queue<byte[]> q = new Queue<byte[]>(); int beat; bool open;
    public void Open() { Opens++; open = true; if (Fault == "off") throw new Lost("can't reach"); if (Fault == "unpaired") throw new Stop("isn't paired"); }
    void Up() { if (!open) throw new Lost("not connected"); }
    void Work() { if (q.Count > 0) Handle(q.Dequeue()); }
    public bool Write(byte[] m)
    {
        Up(); if (m.Length > 244) throw new Stop("message too long"); Writes++;
        if (++beat % 3 != 0) Work();
        if (Fault == "drops" && Writes % 400 == 0) { open = false; throw new Lost("connection dropped"); }
        if (Fault == "restarts" && Writes == 500) { open = false; state = error = size = got = 0; q.Clear(); throw new Lost("connection dropped"); }
        if (q.Count >= 4) { BusyAnswers++; return false; }
        if (Fault == "loses" && Writes >= dropAt) { dropAt += 300; Swallowed++; return true; }
        q.Enqueue(m); return true;
    }
    public byte[] Read()
    {
        Up(); Work(); if (next == 'M') { next = ' '; return Map(); } if (next == 'L') { next = ' '; return new byte[84]; }
        if (cart == 1)
        {
            if (Fault == "cartdrops" && ++asks % 5 == 0) { open = false; throw new Lost("connection dropped"); }
            pct += 7; if (Fault == "nocart") { cart = 3; cartError = 2; } else if (pct >= 100) { pct = 100; cart = 2; Written++; }
        }
        byte[] tail = Fault == "oldfirmware" ? new byte[0] : new byte[] { (byte)cart, (byte)cartError, (byte)pct, 1 };
        return new byte[] { 1, (byte)state, (byte)error, (byte)(Fault == "oldbluetooth" || Fault == "oldfirmware" ? 0 : Fault == "test6" ? 1 : 2) }.Concat(BitConverter.GetBytes(size)).Concat(BitConverter.GetBytes(got)).Concat(BitConverter.GetBytes(50000)).Concat(BitConverter.GetBytes(40000)).Concat(tail).ToArray();
    }
    int at; List<byte> rec = new List<byte>(); char next; public int Packed;
    void Stream(byte[] m)
    {
        int off = BitConverter.ToInt32(m, 1); if (state != 1 || known == 0 || known != size / 4096) return;
        if (off == 0) { if (Fault == "nomemory") { state = 4; error = 6; return; } at = 0; rec.Clear(); }
        if (off != at) return; at += m.Length - 5; Packed += m.Length - 5;
        for (int i = 5; i < m.Length; i++)
        {
            rec.Add(m[i]); if (rec.Count < 4) continue;
            int page = rec[0] | rec[1] << 8, len = rec[2] | rec[3] << 8; if (page * 4096 != got || len == 0 || len > 4096) { state = 4; error = 4; return; }
            if (rec.Count < 4 + len) continue;
            byte[] o = rec.Skip(4).ToArray(); rec.Clear();
            if (len != 4096) { MemoryStream x = new MemoryStream(); using (System.IO.Compression.DeflateStream z = new System.IO.Compression.DeflateStream(new MemoryStream(o), System.IO.Compression.CompressionMode.Decompress)) z.CopyTo(x); o = x.ToArray(); }
            if (o.Length != 4096) { state = 4; error = 4; return; }
            o.CopyTo(Flash, got); got += 4096; Skip();
        }
    }
    void Handle(byte[] m)
    {
        if (m[0] == 'M' && m.Length == 1) { next = 'M'; return; }
        if (m[0] == 'L' && m.Length == 1) { next = 'L'; return; }
        if (cart == 1) return;
        if (m[0] == 'S') { Stream(m); return; }
        if (m[0] == 'B' && m.Length == 37)
        {
            int s = BitConverter.ToInt32(m, 1); byte[] h = m.Skip(5).ToArray();
            if (state == 1 && s == size && h.SequenceEqual(hash)) return;
            size = s; hash = h; got = error = known = 0; state = 1; cart = cartError = pct = 0; if (Fault == "refuses") { state = 4; error = 2; }
        }
        else if (m[0] == 'P' && state == 1 && (m.Length - 3) % 4 == 0)
        {
            int first = BitConverter.ToUInt16(m, 1), n = (m.Length - 3) / 4; if (first == 0) { known = got = 0; Array.Clear(have, 0, 512); }
            if (first != known || first + n > size / 4096) return;
            for (int i = 0; i < n; i++)
            {
                uint want = BitConverter.ToUInt32(m, 3 + i * 4); int at = (first + i) * 4096; have[first + i] = Crc.Of(Flash, at, 4096) == want;
                if (!have[first + i] && want == Crc.Empty) { for (int k = 0; k < 4096; k++) Flash[at + k] = 255; have[first + i] = true; }
                if (Fault == "wrongmap" && !liar && !have[first + i]) { liar = true; have[first + i] = true; }     // a checksum that matches by accident
            }
            known += n; if (known == size / 4096) Skip();
        }
        else if (m[0] == 'D' && state == 1 && BitConverter.ToInt32(m, 1) == got && m.Length - 5 <= size - got)
        {
            if (known != 0 && (known != size / 4096 || m.Length - 5 > 4096 - got % 4096)) return;
            if (got % 4096 == 0) for (int k = 0; k < 4096; k++) Flash[got + k] = 255;
            Sent += m.Length - 5; Array.Copy(m, 5, Flash, got, m.Length - 5); got += m.Length - 5; if (known != 0) Skip(); if (Fault == "damage" && got > 70000) { Flash[60000] ^= 1; Fault = "damaged"; } }
        else if (m[0] == 'E' && state == 1)
        {
            if (got != size) { state = 4; error = 3; return; }
            bool ok = SHA256.Create().ComputeHash(Flash, 0, size).SequenceEqual(hash); state = ok ? 3 : 4; error = ok ? 0 : 4; if (ok && Fault != "oldfirmware") cart = 1;
        }
    }
    public void Dispose() { open = false; }
}

static class Crc
{
    static readonly uint[] T = Enumerable.Range(0, 256).Select(i => { uint c = (uint)i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? (c >> 1) ^ 0xEDB88320 : c >> 1; return c; }).ToArray();
    public static uint Of(byte[] d, int at, int len) { uint c = 0xFFFFFFFF; for (int i = at; i < at + len; i++) c = T[(c ^ d[i]) & 255] ^ (c >> 8); return ~c; }
    public static readonly uint Empty = Of(Enumerable.Repeat((byte)255, 4096).ToArray(), 0, 4096);
}

// The real firmware in Espressif's simulator, reached over a socket instead of the radio.
class Sim : ILink
{
    public static int Port; public static string Fault = ""; static int writes; public static int Pushes, Swallowed; System.Net.Sockets.TcpClient c; System.Net.Sockets.NetworkStream n;
    static int inAir;       // like the radio, it only takes a few messages before it has room again
    static System.Net.Sockets.TcpClient keep;       // the simulator takes one connection for all its life
    public static bool NoList; public bool Quick { get { return !NoList; } }
    public void Open() { if (keep == null) { keep = new System.Net.Sockets.TcpClient("127.0.0.1", Port); keep.NoDelay = true; } c = keep; n = c.GetStream(); n.ReadTimeout = 20000; }
    byte[] Ask(char t, byte[] m, int want)
    {
        if (n == null) throw new Lost("not connected");
        byte[] f = new byte[] { (byte)t, (byte)m.Length, (byte)(m.Length >> 8) }.Concat(m).ToArray(); n.Write(f, 0, f.Length);
        if (t == 'N') { if (++inAir >= 12) { Take(1); inAir--; } return null; }
        Take(inAir); inAir = 0; return Take(want);
    }
    byte[] Take(int want) { byte[] b = new byte[want]; for (int g = 0; g < want; ) { int k = n.Read(b, g, want - g); if (k <= 0) throw new Stop("the simulator is gone"); g += k; } return b; }
    void Trouble() { if (Fault == "drops" && ++writes % 150 == 0) { n = null; throw new Lost("connection dropped"); } }
    public bool Write(byte[] m) { Trouble(); if (m.Length == 1 && m[0] == 'M') next = 66; if (m.Length == 1 && m[0] == 'L') next = 84; return Ask('W', m, 1)[0] == 1; }
    public void Push(byte[] m) { Trouble(); Pushes++; if (Fault == "loses" && Pushes % 97 == 0) { Swallowed++; return; } Ask('N', m, 0); }
    int next = 24;
    public byte[] Read() { int n = next; next = 24; return Ask('S', new byte[0], n); }
    public byte[] Map() { return Ask('M', new byte[0], 66); }
    public void Dispose() { n = null; }
}

class Status { public bool Pages, Packs; public int State, Error, Size, Got, Free, MinFree, Cart, CartError, CartPercent; public bool Writes; }

static class Program
{
    const int Piece = 236;
    static readonly string[] Why = { "no reason given", "wrong size", "it could not save it", "pieces were missing", "it was damaged on the way", "it is not a Game Boy game", "not enough memory to unpack it" };

    static readonly string[] CartWhy = { "no reason given", "it needs the new game chip version", "there is no cartridge in it", "it doesn't know this cartridge", "the cartridge is locked", "the game is too big for this cartridge", "it has no game to write", "the game chip stopped answering", "the cartridge doesn't keep what is written", "not enough memory" };

    static byte[] Load(string path)
    {
        byte[] d = File.ReadAllBytes(path); int n = d.Length;
        if (n < 0x8000 || n > 0x200000 || (n & (n - 1)) != 0) throw new Stop("that is not a Game Boy game (size " + n + ")");
        int sum = 0; for (int i = 0x134; i < 0x14D; i++) sum = (sum - d[i] - 1) & 255;
        if (sum != d[0x14D]) throw new Stop("that is not a Game Boy game (header check)");
        return d;
    }
    static byte[] Begin(byte[] d) { return new byte[] { (byte)'B' }.Concat(BitConverter.GetBytes(d.Length)).Concat(SHA256.Create().ComputeHash(d)).ToArray(); }
    const int Page = 4096;
    static byte[] Data(byte[] d, int at) { return Data(d, at, Piece); }
    static byte[] Data(byte[] d, int at, int most)
    {
        int len = Math.Min(most, d.Length - at); byte[] m = new byte[5 + len];
        m[0] = (byte)'D'; BitConverter.GetBytes(at).CopyTo(m, 1); Array.Copy(d, at, m, 5, len); return m;
    }
    static Status Ask(ILink l)
    {
        byte[] b = l.Read(); if ((b.Length != 20 && b.Length != 24) || b[0] != 1) throw new Stop("the Chromatic has a different Bluetooth firmware version");
        Status s = new Status { Pages = b[3] >= 1, Packs = b[3] >= 2, State = b[1], Error = b[2], Size = BitConverter.ToInt32(b, 4), Got = BitConverter.ToInt32(b, 8), Free = BitConverter.ToInt32(b, 12), MinFree = BitConverter.ToInt32(b, 16) };
        if (b.Length == 24) { s.Cart = b[20]; s.CartError = b[21]; s.CartPercent = b[22]; s.Writes = b[23] == 1; }
        return s;
    }
    static void Put(ILink l, byte[] m)
    {
        for (int i = 0; i < 100; i++) { if (l.Write(m)) return; Thread.Sleep(Nap); }
        throw new Lost("the Chromatic stopped saving");
    }
    static int Nap = 30;
    static string Reason(Status s) { return s.Error >= 0 && s.Error < Why.Length ? Why[s.Error] : "error " + s.Error; }

    static void Give(ILink l, byte[] m) { if (l.Quick) l.Push(m); else Put(l, m); }
    static bool All;        // send every page, whatever the Chromatic says it has
    static bool said;
    static void Sums(ILink l, byte[] d)
    {
        int pages = d.Length / Page;
        for (int first = 0; first < pages; first += 60)
        {
            int n = Math.Min(60, pages - first); byte[] m = new byte[3 + n * 4]; m[0] = (byte)'P'; BitConverter.GetBytes((ushort)first).CopyTo(m, 1);
            for (int i = 0; i < n; i++) BitConverter.GetBytes(Crc.Of(d, (first + i) * Page, Page)).CopyTo(m, 3 + i * 4);
            Put(l, m);
        }
    }
    // The same without the list of what it has (Windows remembers an older firmware): Got jumps over the pages it already holds, so follow it.
    static Status Follow(ILink l, byte[] d, ref int shown)
    {
        Sums(l, d); Status s = null; int sent = 0, still = 0;
        List<int> full = Enumerable.Range(0, d.Length / Page).Where(p => Crc.Of(d, p * Page, Page) != Crc.Empty).ToList();     // blank parts are never sent, so they don't count
        // Its answer to this first piece tells that the comparing is over: kept if page 0 is needed, ignored if not, but Got is past 0 either way
        Put(l, Data(d, 0));
        for (int i = 0; i < 1000; i++) { s = Ask(l); if (s.State != 1) throw new Stop("the Chromatic stopped: " + Reason(s)); if (s.Got > 0) break; if (i % 100 == 99) Put(l, Data(d, 0)); Thread.Sleep(Nap); }
        if (s.Got == 0) throw new Lost("the Chromatic didn't compare the game");
        while (s.Got < d.Length)
        {
            int from = s.Got, end = (from / Page + 1) * Page; if (from % Page == 0 || sent == 0) sent++;
            for (int at = from; at < end; at += Piece) Put(l, Data(d, at, Math.Min(Piece, end - at)));
            int last = -1, same = 0;
            while (true) { s = Ask(l); if (s.State != 1 || s.Got >= end) break; same = s.Got == last ? same + 1 : 0; last = s.Got; if (same > 12) break; Thread.Sleep(Nap / 3); }
            if (s.State != 1) throw new Stop("the Chromatic stopped: " + Reason(s));
            if (s.Got == from) { if (++still > 5) throw new Lost("nothing gets through"); } else still = 0;
            int pc = 100 * full.Count(p => p < s.Got / Page) / Math.Max(full.Count, 1); if (pc >= shown + 10) { shown = pc / 10 * 10; Console.WriteLine("  " + shown + "%"); }
        }
        if (!said) Console.WriteLine("  only " + sent + " of the " + d.Length / Page + " parts had to be sent"); said = true;
        return s;
    }
    // Tells the Chromatic the checksum of every 4 KB page, then sends only the pages it doesn't have, without waiting for an answer each time.
    // Newer firmware gives the list in place of its next status, so this works without pairing again
    static byte[] MapOf(ILink l, bool packs)
    {
        for (int i = 0; i < 300; i++)
        {
            byte[] map = null;
            if (packs) { Put(l, new byte[] { (byte)'M' }); for (int k = 0; k < 20 && (map = l.Read()).Length == 24; k++) Thread.Sleep(Nap / 3); }
            else map = l.Map();
            if (map.Length != 66) throw new Stop("the Chromatic has a different Bluetooth firmware version");
            if (map[0] == 1) return map;
            Status now = Ask(l); if (now.State != 1) throw new Stop("the Chromatic stopped: " + Reason(now)); Thread.Sleep(Nap * 5);
        }
        throw new Lost("the Chromatic didn't compare the game");
    }
    static bool NoPacking;
    static byte[] Pack(byte[] d, int page)
    {
        MemoryStream o = new MemoryStream();
        using (System.IO.Compression.DeflateStream z = new System.IO.Compression.DeflateStream(o, System.IO.Compression.CompressionLevel.Optimal, true)) z.Write(d, page * Page, Page);
        return o.Length < Page ? o.ToArray() : d.Skip(page * Page).Take(Page).ToArray();
    }
    // Only the pages it doesn't have, each packed on its own, as one stream.
    static Status Packed(ILink l, byte[] d, ref int shown)
    {
        Status s = null; int still = 0, last = -1;
        while (true)
        {
            Sums(l, d); byte[] map = MapOf(l, true); s = Ask(l); if (s.State != 1) throw new Stop("the Chromatic stopped: " + Reason(s));
            List<int> pages = Enumerable.Range(0, d.Length / Page).Where(p => (map[2 + p / 8] >> (p % 8) & 1) == 0).ToList();
            if (pages.Count == last) { if (++still > 5) throw new Lost("nothing gets through"); } else still = 0; last = pages.Count;
            MemoryStream all = new MemoryStream();
            foreach (int p in pages) { byte[] k = Pack(d, p); all.Write(new byte[] { (byte)p, (byte)(p >> 8), (byte)k.Length, (byte)(k.Length >> 8) }, 0, 4); all.Write(k, 0, k.Length); }
            byte[] b = all.ToArray();
            if (!said) Console.WriteLine("  sending " + pages.Count + " of the " + d.Length / Page + " parts, packed from " + pages.Count * 4 + " KB to " + (b.Length + 1023) / 1024 + " KB"); said = true;
            if (pages.Count == 0) return s;
            const int Bit = 239; int msgs = (b.Length + Bit - 1) / Bit;
            for (int i = 0; i < msgs; i++)
            {
                int n = Math.Min(Bit, b.Length - i * Bit); byte[] m = new byte[5 + n]; m[0] = (byte)'S'; BitConverter.GetBytes(i * Bit).CopyTo(m, 1); Array.Copy(b, i * Bit, m, 5, n);
                if (l.Quick) l.Push(m); else Put(l, m);
                int pc = 100 * (i + 1) / msgs; if (pc >= shown + 10) { shown = pc / 10 * 10; Console.WriteLine("  " + shown + "%"); }
                if (i % 64 == 63) { Status now = Ask(l); Trouble(now); if (now.Got == s.Got && l.Quick) break; s = now; }
            }
            int at = -1, same = 0;
            for (int i = 0; i < 400; i++) { s = Ask(l); if (s.State != 1 || s.Got >= d.Length) break; same = s.Got == at ? same + 1 : 0; at = s.Got; if (same > 12) break; Thread.Sleep(Nap); }
            Trouble(s); if (s.Got >= d.Length) return s;
        }
    }
    static void Trouble(Status s)
    {
        if (s.State == 1) return;
        if (s.Error == 4 || s.Error == 6) { NoPacking = true; throw new Lost("packing didn't work, sending it unpacked"); }
        throw new Stop("the Chromatic stopped: " + Reason(s));
    }
    static uint[] Log(ILink l)
    {
        Put(l, new byte[] { (byte)'L' });
        for (int k = 0; k < 20; k++) { byte[] b = l.Read(); if (b.Length == 84) return Enumerable.Range(0, 21).Select(i => BitConverter.ToUInt32(b, i * 4)).ToArray(); Thread.Sleep(30); }
        throw new Lost("no log");
    }
    static readonly string[] SpeedWhy = { "not tried", "WORKS", "the game chip doesn't know it", "no clean answer", "too fast for the cartridge", "broke later" };
    static void Show(uint[] g, TextWriter o)
    {
        if (g[0] != 1) { o.WriteLine("no write since it was switched on"); return; }
        o.WriteLine("cartridge chip " + g[1].ToString("X8") + ", erases " + (g[11] == 0 ? "nothing this time" : g[12] == 1 ? "4 KB parts" : "64 KB blocks"));
        for (int i = 0; i < 4; i++) { uint c = g[2] >> (8 * i) & 255, w = g[3] >> (8 * i) & 255; o.WriteLine("wire at " + (c == 0 ? 0 : 8388608 / c) + ": " + (w < SpeedWhy.Length ? SpeedWhy[w] : w.ToString())); }
        o.WriteLine("ended at " + (g[4] == 0 ? "the normal 115200" : (8388608 / g[4]).ToString()) + "; asked again " + g[5] + ", unanswered " + g[6] + (g[6] > 0 ? " (first: question " + (g[14] >> 24) + " at " + (g[14] & 0xFFFFFF).ToString("X6") + ")" : "") + ", too early " + g[7] + ", short " + g[8] + ", last flags " + g[13].ToString("X2"));
        o.WriteLine("parts written " + g[10] + ", erases " + g[11] + ", pieces " + g[9]);
        o.WriteLine("ms: wire " + g[15] + ", compare " + g[16] + ", erase " + g[17] + ", send " + g[18] + ", verify " + g[19] + ", total " + g[20]);
    }
    static void KeepLog(ILink l)
    {
        try { StringWriter w = new StringWriter(); Show(Log(l), w); File.AppendAllText(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "cartridge-writes.log"), DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss ") + Radio1.Who + "\r\n" + w + "\r\n"); }
        catch (Exception) { }       // the game is on the cartridge; the log is only for finding out why it was slow
    }
    static bool packs; static Sim LastSim;
    static Status Changes(ILink l, byte[] d, ref int shown)
    {
        int pages = d.Length / Page; byte[] map = null; Sums(l, d);
        map = MapOf(l, packs);
        List<int> todo = new List<int>(); int changed = 0;
        for (int p = 0; p < pages; p++)
            if ((map[2 + p / 8] >> (p % 8) & 1) == 0) { changed++; for (int at = 0; at < Page; at += Piece) todo.Add(p * Page + at); }
        if (!said) Console.WriteLine("  the Chromatic already has " + (pages - changed) + " of the " + pages + " parts, sending " + changed); said = true;
        Status s = Ask(l); int still = 0;
        while (s.Got < d.Length)
        {
            int start = todo.FindIndex(x => x >= s.Got), before = s.Got; if (start < 0) throw new Lost("the Chromatic lost its place");
            for (int i = start; i < todo.Count; i++)
            {
                Give(l, Data(d, todo[i], Math.Min(Piece, Page - todo[i] % Page))); int pc = 100 * (i + 1) / todo.Count;
                if (pc >= shown + 10) { shown = pc / 10 * 10; Console.WriteLine("  " + shown + "%"); }
                if (i % 64 == 63) { Status now = Ask(l); if (now.State != 1) throw new Stop("the Chromatic stopped: " + Reason(now)); if (i >= 40 && now.Got <= todo[i - 40]) break; }
            }
            // wait until it has saved what is on its way, then see if anything is missing
            int last = -1, same = 0;
            for (int i = 0; i < 400; i++) { s = Ask(l); if (s.State != 1 || s.Got >= d.Length) break; same = s.Got == last ? same + 1 : 0; last = s.Got; if (same > 12) break; Thread.Sleep(Nap); }
            if (s.State != 1) throw new Stop("the Chromatic stopped: " + Reason(s));
            if (s.Got == before && ++still > 5) throw new Lost("nothing gets through"); if (s.Got != before) still = 0;
        }
        return s;
    }

    // One connection. The start message makes the Chromatic carry on if it already has part of this game.
    static Status Once(ILink l, byte[] d, ref int shown, ref bool ended)
    {
        l.Open(); Status s = Ask(l);
        // Everything was sent before the connection broke: starting again would write the cartridge twice
        if (ended && s.Size == d.Length && (s.State == 2 || s.State == 3)) return Checked(l);
        ended = false;
        if (s.Cart == 1) throw new Stop("the Chromatic is still writing the last game on the cartridge. Wait for DONE!");
        Put(l, Begin(d));
        for (int i = 0; i < 40; i++) { s = Ask(l); if (s.Size == d.Length && (s.State == 1 || (s.State == 4 && i > 15))) break; Thread.Sleep(Nap); }
        if (s.State != 1 || s.Size != d.Length) throw new Stop("the Chromatic refused the game: " + Reason(s));
        bool byPage = s.Pages && !All;
        packs = s.Packs;
        if (byPage) s = packs && !NoPacking ? Packed(l, d, ref shown) : l.Quick || packs ? Changes(l, d, ref shown) : Follow(l, d, ref shown);
        int still = 0;
        while (s.Got < d.Length)
        {
            int before = s.Got;
            for (int at = s.Got; at < d.Length; at += Piece)
            {
                Put(l, Data(d, at)); int pc = (int)(100L * Math.Min(at + Piece, d.Length) / d.Length);
                if (pc >= shown + 10) { shown = pc / 10 * 10; Console.WriteLine("  " + shown + "%"); }
                if (at / Piece % 64 == 63) { Status now = Ask(l); if (now.State != 1) throw new Stop("the Chromatic stopped: " + Reason(now)); if (now.Got < at - 6 * Piece) break; }
            }
            for (int i = 0; i < 60; i++) { Status now = Ask(l); bool same = now.Got == s.Got && i > 5; s = now; if (s.State != 1 || s.Got >= d.Length || same) break; Thread.Sleep(Nap); }
            if (s.State != 1) throw new Stop("the Chromatic stopped: " + Reason(s));
            if (s.Got == before && ++still > 5) throw new Lost("nothing gets through"); if (s.Got != before) still = 0;
        }
        ended = true; Put(l, new byte[] { (byte)'E' });
        try { return Checked(l); }
        catch (Stop) { if (!byPage || Ask(l).Error != 4) throw; All = true; ended = false; shown = 0; throw new Lost("the parts it had didn't fit, sending everything"); }
    }
    static Status Checked(ILink l)
    {
        Status s = null;
        for (int i = 0; i < 700; i++) { s = Ask(l); if (s.State >= 3) break; if (s.State == 1 && i % 20 == 19) Put(l, new byte[] { (byte)'E' }); Thread.Sleep(Nap * 3); }
        if (s.State < 3) throw new Lost("the Chromatic takes too long to check the game");
        if (s.State != 3) throw new Stop("the copy isn't good: " + Reason(s));
        return s;
    }
    // The Chromatic writes the cartridge by itself; this only watches.
    static void Watch(ILink l, ref int shown)
    {
        int last = -1, same = 0; bool began = shown > 0;
        while (true)
        {
            Status s = Ask(l);
            if (s.Cart == 2) return;
            if (s.Cart == 3) throw new Stop("the game arrived, but it isn't on the cartridge: " + (s.CartError < CartWhy.Length ? CartWhy[s.CartError] : "error " + s.CartError) + ". Look at the Chromatic: A tries again");
            if (s.Cart == 1) { began = true; if (s.CartPercent >= shown + 10) { shown = s.CartPercent / 10 * 10; Console.WriteLine("  cartridge " + shown + "%"); } }
            same = s.Cart == 1 && s.CartPercent != last ? 0 : same + 1; last = s.CartPercent;
            if (s.Cart == 0 && same > 33) throw new Stop(began ? "the Chromatic closed the result. Look at its screen, or start the game to check" : "the game arrived, but the Chromatic didn't start writing the cartridge");
            if (same > 400) throw new Stop("the cartridge writing doesn't move on. Look at the Chromatic's screen");
            Thread.Sleep(Nap * 10);
        }
    }
    static void Send(ILink l, byte[] d)
    {
        System.Diagnostics.Stopwatch w = System.Diagnostics.Stopwatch.StartNew(); int shown = 0, cart = 0; bool ended = false, said = false;
        for (int go = 1; ; go++)
        {
            try
            {
                Status s = Once(l, d, ref shown, ref ended);
                if (!said) Console.WriteLine("SAVED AND CHECKED on the Chromatic: " + d.Length / 1024 + " KB in " + (int)w.Elapsed.TotalSeconds + " s. Its free memory: " + s.Free + ", lowest " + s.MinFree + ".");
                if (!s.Writes) { Console.WriteLine("This Chromatic has the older version: press A on it to put the game on the cartridge."); return; }
                if (!said) Console.WriteLine("Writing the cartridge. Don't turn the Chromatic off..."); said = true;
                Watch(l, ref cart); if (packs && !(l is Pretend)) KeepLog(l);
                Console.WriteLine("DONE! The game is on the cartridge. Everything took " + (int)w.Elapsed.TotalSeconds + " s."); return;
            }
            catch (Lost e)
            {
                if (go >= 6) throw new Stop(said ? "lost the connection, but the game arrived and the Chromatic writes it by itself. Look at its screen" : e.Message);
                Console.WriteLine("  connection trouble (" + e.Message + "), trying again..."); l.Dispose(); Thread.Sleep(Nap * 70);
            }
            finally { l.Dispose(); }
        }
    }
    static int Main(string[] a)
    {
        try
        {
            Radio1.timeBeginPeriod(1);
            if (a.Length >= 2 && a[a.Length - 2] == "to") { Radio1.Who = a[a.Length - 1]; a = a.Take(a.Length - 2).ToArray(); }
            if (a.Length == 1 && a[0] == "check")
            {
                if (!Radio1.SelfTest()) throw new Stop("Windows changes the messages");
                Radio1.CheckPc(); int n = Radio1.Paired().Count;
                Console.WriteLine("PC Bluetooth: ON. Paired as \"" + Radio1.Who + "\": " + n + (n == 1 ? ". Ready to send." : ". Pair exactly one first.")); return n == 1 ? 0 : 1;
            }
            if (a.Length == 1 && a[0] == "test")
            {
                // Connects with the saved pairing and only reads. Windows says "disconnected" between uses; that is normal.
                for (int go = 1; ; go++)
                {
                    Radio1 l = new Radio1();
                    try { l.Open(); Status s = Ask(l); Console.WriteLine("CONNECTED without a new code, and the Chromatic answers. The pairing is good."); return 0; }
                    catch (Lost e) { if (go >= 4) throw new Stop(e.Message); Console.WriteLine("  " + e.Message + " Trying again..."); Thread.Sleep(2000); }
                    finally { l.Dispose(); }
                }
            }
            if (a.Length == 1 && a[0] == "log")
            {
                Radio1 l = new Radio1(); try { l.Open(); if (!Ask(l).Packs) throw new Stop("this Chromatic's firmware doesn't keep a log yet"); Show(Log(l), Console.Out); } finally { l.Dispose(); }
                return 0;
            }
            if (a.Length == 1 && a[0] == "speed")
            {
                // Only reads, so nothing changes on the Chromatic. A read takes as long as sending one piece.
                Radio1.Hurry = false; Radio1 l = new Radio1();
                try
                {
                    l.Open(); Ask(l);
                    for (int round = 0; round < 2; round++)
                    {
                        if (round == 1) { Console.WriteLine("asking for the fast connection: " + l.Faster()); Thread.Sleep(3000); }
                        System.Diagnostics.Stopwatch w = System.Diagnostics.Stopwatch.StartNew(); for (int i = 0; i < 60; i++) Ask(l);
                        double ms = w.Elapsed.TotalMilliseconds / 60; string every; try { every = l.Interval(); } catch (Exception) { every = "unknown"; }
                        Console.WriteLine((round == 0 ? "before: " : "after:  ") + ms.ToString("0") + " ms per piece (they talk every " + every + "), so 256 KB would take about " + (ms * 1111 / 1000).ToString("0") + " s");
                    }
                }
                finally { l.Dispose(); }
                return 0;
            }
            if (a.Length == 3 && a[0] == "plan")
            {
                byte[] d = Load(a[1]); List<byte[]> m = new List<byte[]> { Begin(d) }; for (int at = 0; at < d.Length; at += Piece) m.Add(Data(d, at)); m.Add(new byte[] { (byte)'E' });
                File.WriteAllLines(a[2], m.Select(x => BitConverter.ToString(x).Replace("-", "").ToLower())); return 0;
            }
            if (a.Length == 2 && a[0] == "send") { byte[] d = Load(a[1]); Console.WriteLine("Sending " + Path.GetFileName(a[1]) + " (" + d.Length / 1024 + " KB) over Bluetooth to \"" + Radio1.Who + "\"..."); Send(new Radio1(), d); return 0; }
            if (a.Length >= 2 && a[0] == "pretend")
            {
                Nap = 0; byte[] d = Load(a[1]); Pretend.NoList = a.Contains("nolist"); a = a.Where(x => x != "nolist").ToArray(); Pretend p = new Pretend(); if (a.Length > 2) p.Fault = a[2];
                if (a.Length > 3) { byte[] o = Load(a[3]); o.CopyTo(p.Flash, 0); }      // what an earlier game left there
                try { Send(p, d); } finally { Console.WriteLine("pretend: sent " + p.Sent + "+" + p.Packed + " bytes, connected " + p.Opens + "x, " + p.Writes + " messages, " + p.Swallowed + " lost, busy " + p.BusyAnswers + "x, cartridge written " + p.Written + "x, exact copy: " + p.Flash.Take(d.Length).SequenceEqual(d)); }
                return 0;
            }
            if (a.Length >= 3 && a[0] == "simulator")
            {
                byte[] d = Load(a[1]); Sim.Port = int.Parse(a[2]); Sim.NoList = a.Contains("nolist"); if (a.Length > 3) Sim.Fault = a[3];
                LastSim = new Sim(); try { Send(LastSim, d); } catch (Stop e) { Console.WriteLine("STOP: " + e.Message); LastSim.Open(); Show(Log(LastSim), Console.Out); return 1; } finally { Console.WriteLine("simulator: " + Sim.Pushes + " quick messages, " + Sim.Swallowed + " lost on purpose"); }
                LastSim.Open(); Show(Log(LastSim), Console.Out);
                return 0;
            }
            Console.WriteLine("use: send game.gbc | check | test | speed | log"); return 2;
        }
        catch (Stop e) { Console.WriteLine("STOP: " + e.Message); return 1; }
        catch (Lost e) { Console.WriteLine("STOP: " + e.Message); return 1; }
        catch (IOException e) { Console.WriteLine("STOP: " + e.Message); return 1; }
    }
}
