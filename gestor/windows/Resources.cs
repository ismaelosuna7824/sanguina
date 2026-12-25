// Puts the icon, the manifest and the version into a program, and makes it one of windows instead of the
// console. The linker of Blood has no option for any of them. C# 5: it runs in the PowerShell of Windows.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class Resources {
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr BeginUpdateResource(string file, bool delete);
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool UpdateResource(IntPtr update, IntPtr type, IntPtr name, ushort language, byte[] data, int size);
    [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool EndUpdateResource(IntPtr update, bool discard);

    const int Icon = 3, IconGroup = 14, Version = 16, Manifest = 24;

    static void Put(IntPtr update, int type, int name, byte[] data) {
        if (!UpdateResource(update, (IntPtr)type, (IntPtr)name, 0, data, data.Length)) throw new Win32Exception();
    }

    public static void Write(string program, string icon, string manifest, string description, string product, string version) {
        SetWindowed(program);
        byte[] ico = File.ReadAllBytes(icon);
        IntPtr update = BeginUpdateResource(program, true);
        if (update == IntPtr.Zero) throw new Win32Exception();
        int count = BitConverter.ToUInt16(ico, 4);
        // The list in the file says where each picture is; the one in a program, its number.
        MemoryStream group = new MemoryStream();
        group.Write(ico, 0, 6);
        for (int i = 0; i < count; i++) {
            int at = 6 + 16 * i, size = BitConverter.ToInt32(ico, at + 8), from = BitConverter.ToInt32(ico, at + 12);
            byte[] picture = new byte[size];
            Array.Copy(ico, from, picture, 0, size);
            Put(update, Icon, i + 1, picture);
            group.Write(ico, at, 12);
            group.Write(BitConverter.GetBytes((ushort)(i + 1)), 0, 2);
        }
        Put(update, IconGroup, 1, group.ToArray());
        Put(update, Manifest, 1, File.ReadAllBytes(manifest));
        Put(update, Version, 1, VersionInfo(description, product, version, Path.GetFileName(program)));
        if (!EndUpdateResource(update, false)) throw new Win32Exception();
    }

    static void SetWindowed(string program) {
        using (FileStream f = new FileStream(program, FileMode.Open, FileAccess.ReadWrite)) {
            BinaryReader r = new BinaryReader(f);
            f.Position = 0x3C;
            int head = r.ReadInt32();
            f.Position = head;
            if (r.ReadUInt32() != 0x4550) throw new InvalidDataException(program);
            // After the signature, the file header and 68 bytes of the optional header.
            f.Position = head + 4 + 20 + 68;
            f.WriteByte(2);
            f.WriteByte(0);
        }
    }

    // A block of VERSIONINFO: its length, the one of its value, whether that is text, a name, and what is in it.
    static byte[] Block(string name, byte[] value, bool isText, params byte[][] inside) {
        MemoryStream s = new MemoryStream();
        BinaryWriter w = new BinaryWriter(s, Encoding.Unicode);
        w.Write((ushort)0);
        w.Write((ushort)(isText ? value.Length / 2 : value.Length));
        w.Write((ushort)(isText ? 1 : 0));
        w.Write(Encoding.Unicode.GetBytes(name + "\0"));
        Align(w);
        w.Write(value);
        foreach (byte[] b in inside) {
            Align(w);
            w.Write(b);
        }
        byte[] all = s.ToArray();
        BitConverter.GetBytes((ushort)all.Length).CopyTo(all, 0);
        return all;
    }

    static void Align(BinaryWriter w) {
        w.Flush();
        while (w.BaseStream.Position % 4 != 0) w.Write((byte)0);
    }

    static byte[] Text(string key, string value) { return Block(key, Encoding.Unicode.GetBytes(value + "\0"), true); }

    static byte[] VersionInfo(string description, string product, string version, string file) {
        string[] n = version.Split('-')[0].Split('.');
        uint high = uint.Parse(n[0]) << 16 | uint.Parse(n[1]), low = uint.Parse(n[2]) << 16;
        MemoryStream s = new MemoryStream();
        BinaryWriter w = new BinaryWriter(s);
        foreach (uint v in new uint[] { 0xFEEF04BD, 0x10000, high, low, high, low, 0x3F, 0, 0x40004, 1, 0, 0, 0 }) w.Write(v);
        byte[] texts = Block("040904b0", new byte[0], true, Text("FileDescription", description), Text("FileVersion", version), Text("ProductName", product),
            Text("ProductVersion", version), Text("OriginalFilename", file), Text("LegalCopyright", "GPL-3.0"));
        return Block("VS_VERSION_INFO", s.ToArray(), false, Block("StringFileInfo", new byte[0], true, texts),
            Block("VarFileInfo", new byte[0], true, Block("Translation", new byte[] { 0x09, 0x04, 0xB0, 0x04 }, false)));
    }
}
