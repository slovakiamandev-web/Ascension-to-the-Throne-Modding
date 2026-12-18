// The game exe check of the AttT Mod Manager.
//
// The framework's DLLs patch the game's code. Each of them first compares the exact bytes at every spot it
// needs and switches its feature off when they differ - nothing is patched blindly, but on an exe we do not
// know (another edition, a modified or cracked exe) features go off silently. This runs the same comparisons
// on the exe file before the game starts, so the player is told which features will be off, and the report
// (with the exe's fingerprint and the last game run's own findings) can be sent to us as it is.
//
// The sites are generated from the DLL sources by tools/manager/make_exe_checks.py (ExeChecks.cs).
using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Windows.Forms;

namespace AttTModManager
{
    class Site
    {
        public readonly uint Va;
        public readonly int[] Bytes;          // -1 = any byte
        public Site(uint va, string hex)
        {
            Va = va;
            Bytes = hex.Split(' ').Select(t => t == "??" ? -1 : Convert.ToInt32(t, 16)).ToArray();
        }
    }

    class Feature
    {
        public readonly string Key, Name, Loses, SequelLoses;
        public readonly Site[] Sites, SequelSites;          // the original game's spots / the sequel's
        public Feature(string key, string name, string loses, string sequelLoses, Site[] sites, Site[] sequelSites)
        { Key = key; Name = name; Loses = loses; SequelLoses = sequelLoses; Sites = sites; SequelSites = sequelSites; }
        public Site[] For(bool sequel) { return sequel ? SequelSites : Sites; }
        public string LosesFor(bool sequel) { return sequel ? SequelLoses : Loses; }
    }

    class FeatureResult
    {
        public Feature Feature;
        public bool Ok;
        public string Why;                    // null when Ok
    }

    class ExeResult
    {
        public string ExePath, Sha256, CodeMd5, Known;   // Known = the build's name, null = not one we know
        public long Size;
        public bool LargeAddress;
        public bool Checked;                  // the sites were compared
        public bool Sequel;                   // checked as the sequel (Ascension to the Throne: Valkyrie)
        public List<FeatureResult> Features = new List<FeatureResult>();
        public string Error;                  // the exe could not be read
        public IEnumerable<FeatureResult> Off { get { return Features.Where(f => !f.Ok); } }
    }

    static partial class ExeCheck
    {
        // MD5 of the exe from 0x1000 on (the code and data; the header is left out, so the "4 GB" flag and the
        // Polish edition's header do not matter) -> the build's name.
        static readonly Dictionary<string, string> KnownBuilds = new Dictionary<string, string>
        {
            { "8b408754914b39862cc50a8fe82cc39b", "Ascension to the Throne, Steam 1.1.128.0 (all languages)" },
            { "35ce5add8a37f2a305b7e404b42cde56", "Ascension to the Throne: Valkyrie (Steam)" },
        };
        const string SequelMd5 = "35ce5add8a37f2a305b7e404b42cde56";

        // features that only work when another one does
        static readonly Dictionary<string, string> Needs = new Dictionary<string, string>
        {
            { "continents", "files" }, { "forests", "files" }, { "losable", "battle" }, { "shields", "battle" }, { "ground", "battle" },
            { "swap", "battle" }, { "spellclass", "battle" }, { "castanim", "battle" },
        };

        public static string ExePath(string gameDir) { return Path.Combine(gameDir, "ATThrone.exe"); }
        static string StatePath(string gameDir) { return Path.Combine(gameDir, "ModFramework", "exe_check.txt"); }
        public static string RunStatusPath(string gameDir) { return Path.Combine(gameDir, "ModFramework", "framework_status.txt"); }

        public static ExeResult Run(string gameDir)
        {
            var r = new ExeResult { ExePath = ExePath(gameDir) };
            byte[] b;
            try { b = File.ReadAllBytes(r.ExePath); }
            catch (Exception ex) { r.Error = ex.Message; return r; }
            r.Size = b.Length;
            using (var sha = SHA256.Create()) r.Sha256 = Hex(sha.ComputeHash(b));
            using (var md5 = MD5.Create()) r.CodeMd5 = b.Length > 0x1000 ? Hex(md5.ComputeHash(b, 0x1000, b.Length - 0x1000)) : "";
            string known;
            r.Known = KnownBuilds.TryGetValue(r.CodeMd5, out known) ? known : null;
            try { r.LargeAddress = LargeAddress.IsSet(gameDir); } catch (Exception) { }
            List<Section> secs;
            try { secs = Sections(b); }
            catch (Exception ex) { r.Error = "not a Windows program (" + ex.Message + ")"; return r; }
            r.Checked = true;
            // which game: a known build says it; for any other exe, the game whose spots fit better
            if (r.Known != null) r.Sequel = r.CodeMd5 == SequelMd5;
            else r.Sequel = Matching(b, secs, true) > Matching(b, secs, false);
            foreach (var f in Features)
            {
                if (f.For(r.Sequel).Length == 0) continue;     // a feature that game has no use for (Bink videos: the original only)
                var fr = new FeatureResult { Feature = f, Ok = true };
                foreach (var s in f.For(r.Sequel))
                {
                    long at = FileOffset(secs, s.Va);
                    if (at < 0 || at + s.Bytes.Length > b.Length) { fr.Ok = false; fr.Why = string.Format("code at {0:X} is missing", s.Va); break; }
                    for (int i = 0; i < s.Bytes.Length; i++)
                        if (s.Bytes[i] >= 0 && b[at + i] != s.Bytes[i])
                        {
                            fr.Ok = false;
                            fr.Why = string.Format("code at {0:X} differs", s.Va + (uint)i);
                            break;
                        }
                    if (!fr.Ok) break;
                }
                r.Features.Add(fr);
            }
            foreach (var fr in r.Features)
            {
                string need;
                if (!fr.Ok || !Needs.TryGetValue(fr.Feature.Key, out need)) continue;
                var other = r.Features.FirstOrDefault(x => x.Feature.Key == need);
                if (other != null && !other.Ok) { fr.Ok = false; fr.Why = "needs \"" + other.Feature.Name + "\""; }
            }
            return r;
        }

        // How many of one game's spots hold the bytes the DLLs expect.
        static int Matching(byte[] b, List<Section> secs, bool sequel)
        {
            int n = 0;
            foreach (var f in Features)
                foreach (var s in f.For(sequel))
                {
                    long at = FileOffset(secs, s.Va);
                    if (at < 0 || at + s.Bytes.Length > b.Length) continue;
                    bool ok = true;
                    for (int i = 0; i < s.Bytes.Length && ok; i++) ok = s.Bytes[i] < 0 || b[at + i] == s.Bytes[i];
                    if (ok) n++;
                }
            return n;
        }

        // A short line for the window title.
        public static string Summary(ExeResult r)
        {
            if (r.Error != null) return "game exe: could not be read";
            int off = r.Off.Count();
            if (r.Known != null && off == 0) return "game exe: known";
            if (off == 0) return "game exe: not one we know, but every check passed";
            return "game exe: not one we know - " + off + " feature(s) off";
        }

        // The full report, to show and to copy into a bug report.
        public static string Report(string gameDir, ExeResult r, string frameworkVersion)
        {
            var t = new StringBuilder();
            t.AppendLine("AttT Mod Framework " + (frameworkVersion ?? "?") + " - game exe check");
            t.AppendLine(DateTime.Now.ToString("yyyy-MM-dd HH:mm"));
            t.AppendLine();
            if (r.Error != null)
            {
                t.AppendLine("ATThrone.exe could not be read: " + r.Error);
                return t.ToString();
            }
            t.AppendLine("Exe:      " + (r.Known ?? "NOT one the framework knows"));
            t.AppendLine("Size:     " + r.Size + " bytes" + (r.LargeAddress ? ", 4 GB flag set" : ""));
            t.AppendLine("SHA-256:  " + r.Sha256);
            t.AppendLine("Code MD5: " + r.CodeMd5);
            if (r.Known == null && r.Checked)
                t.AppendLine("Checked as: " + (r.Sequel ? "Ascension to the Throne: Valkyrie" : "Ascension to the Throne") + " (its code fits that game better)");
            t.AppendLine();
            if (r.Checked)
            {
                var off = r.Off.ToList();
                t.AppendLine(off.Count == 0
                    ? "Every feature that changes the game's code will work."
                    : off.Count + " feature(s) will be OFF, because this exe's code differs from the one they were made for:");
                t.AppendLine();
                foreach (var fr in r.Features)
                {
                    t.AppendLine((fr.Ok ? "  OK   " : "  OFF  ") + fr.Feature.Name + (fr.Ok ? "" : "  (" + fr.Why + ")"));
                    if (!fr.Ok) t.AppendLine("         " + fr.Feature.LosesFor(r.Sequel));
                }
                t.AppendLine();
                t.AppendLine(r.Sequel
                    ? "Everything else - mods' quests, items, spells, keys, mouse speed - does not depend on the exe."
                    : "Everything else - quests, items, spells, companions, keys, mouse speed - does not depend on the exe.");
                if (off.Count > 0)
                    t.AppendLine("The game still runs: these features switch themselves off instead of changing code they do not know.");
            }
            var run = RunStatusPath(gameDir);
            if (File.Exists(run))
            {
                t.AppendLine();
                t.AppendLine("Last game run (" + File.GetLastWriteTime(run).ToString("yyyy-MM-dd HH:mm") + "):");
                try { foreach (var line in File.ReadAllLines(run)) t.AppendLine("  " + line); }
                catch (Exception ex) { t.AppendLine("  (could not be read: " + ex.Message + ")"); }
            }
            return t.ToString();
        }

        // Has the player already been told about this exe? (asked once per exe; the menu shows it again any time)
        public static bool AlreadyShown(string gameDir, ExeResult r)
        {
            try { return File.Exists(StatePath(gameDir)) && File.ReadAllText(StatePath(gameDir)).Trim() == r.Sha256; }
            catch (Exception) { return false; }
        }

        public static void MarkShown(string gameDir, ExeResult r)
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(StatePath(gameDir)));
                File.WriteAllText(StatePath(gameDir), r.Sha256 + "\r\n");
            }
            catch (Exception) { }
        }

        static string Hex(byte[] h) { return string.Concat(h.Select(x => x.ToString("x2"))); }

        class Section { public uint Va, Size, Raw, RawSize; }

        static List<Section> Sections(byte[] b)
        {
            int pe = BitConverter.ToInt32(b, 0x3C);
            if (pe < 0 || pe + 24 > b.Length || BitConverter.ToUInt32(b, pe) != 0x4550) throw new InvalidDataException("no PE header");
            int n = BitConverter.ToUInt16(b, pe + 6), opt = BitConverter.ToUInt16(b, pe + 20);
            uint imageBase = BitConverter.ToUInt32(b, pe + 24 + 28);
            var list = new List<Section>();
            for (int i = 0; i < n; i++)
            {
                int s = pe + 24 + opt + i * 40;
                uint vsize = BitConverter.ToUInt32(b, s + 8), va = BitConverter.ToUInt32(b, s + 12);
                uint rsize = BitConverter.ToUInt32(b, s + 16), raw = BitConverter.ToUInt32(b, s + 20);
                list.Add(new Section { Va = imageBase + va, Size = Math.Max(vsize, rsize), Raw = raw, RawSize = rsize });
            }
            return list;
        }

        static long FileOffset(List<Section> secs, uint va)
        {
            foreach (var s in secs)
                if (va >= s.Va && va - s.Va < s.Size && va - s.Va < s.RawSize) return s.Raw + (va - s.Va);
            return -1;
        }
    }

    // The report in a window the player can copy from.
    class ReportForm : Form
    {
        public ReportForm(string title, string intro, string report)
        {
            Text = title;
            Font = new Font("Segoe UI", 9f);
            Size = new Size(760, 560);
            MinimumSize = new Size(500, 300);
            StartPosition = FormStartPosition.CenterParent;
            var top = new Label { Text = intro, Dock = DockStyle.Top, Height = intro.Length == 0 ? 0 : 64, Padding = new Padding(8, 8, 8, 0) };
            var box = new TextBox
            {
                Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Both, WordWrap = true, Dock = DockStyle.Fill,
                Font = new Font("Consolas", 9f), Text = report.Replace("\r\n", "\n").Replace("\n", "\r\n")
            };
            var bar = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 42, FlowDirection = FlowDirection.RightToLeft, Padding = new Padding(6) };
            var close = new Button { Text = "Close", Width = 100, Height = 28 };
            var copy = new Button { Text = "Copy report", Width = 120, Height = 28 };
            close.Click += delegate { Close(); };
            copy.Click += delegate
            {
                try { Clipboard.SetText(box.Text); copy.Text = "Copied"; }
                catch (Exception ex) { MessageBox.Show(this, ex.Message, "Could not copy"); }
            };
            bar.Controls.Add(close);
            bar.Controls.Add(copy);
            Controls.Add(box);
            Controls.Add(top);
            Controls.Add(bar);
            AcceptButton = close;
            CancelButton = close;
            Shown += delegate { box.SelectionLength = 0; close.Focus(); };
        }
    }
}
