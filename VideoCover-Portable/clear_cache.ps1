param(
    [Parameter(Mandatory = $true)]
    [string]$CacheDirectory
)

$ErrorActionPreference = 'Stop'

# This is the same 128-bit path fingerprint used by cover_cache.h.
# A filename pattern alone is never enough to authorize deletion.
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Text;
public static class VideoCoverCacheIdentity {
    public static string FileNameForVideo(string sourcePath) {
        string key = Path.GetFullPath(sourcePath).Replace('/', '\\').ToLowerInvariant();
        ulong h1 = 14695981039346656037UL;
        ulong h2 = 1099511628211UL ^ 0x9e3779b97f4a7c15UL;
        unchecked {
            foreach (char ch in key) {
                ushort v = (ushort)ch;
                for (int shift = 0; shift <= 8; shift += 8) {
                    byte b = (byte)((v >> shift) & 0xff);
                    h1 = (h1 ^ b) * 1099511628211UL;
                    h2 ^= (ulong)b + 0x9e3779b97f4a7c15UL + (h2 << 6) + (h2 >> 2);
                    h2 *= 0x100000001b3UL;
                }
            }
        }
        return h1.ToString("x16") + h2.ToString("x16") + ".jpg";
    }
    public static string ReadSourcePath(string jpgPath) {
        byte[] b = File.ReadAllBytes(jpgPath);
        if (b.Length < 4 || b[0] != 0xff || b[1] != 0xd8) return null;
        byte[][] chunks = null;
        int expected = 0, p = 2;
        while (p + 4 <= b.Length) {
            if (b[p] != 0xff) break;
            while (p < b.Length && b[p] == 0xff) p++;
            if (p >= b.Length) break;
            byte marker = b[p++];
            if (marker == 0xda || marker == 0xd9) break;
            if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
            if (p + 2 > b.Length) break;
            int len = (b[p] << 8) | b[p + 1];
            if (len < 2 || p + len > b.Length) break;
            int payload = p + 2, payloadLen = len - 2;
            if (marker == 0xef && payloadLen >= 8 && b[payload] == 0x56 && b[payload+1] == 0x43 && b[payload+2] == 0x4d && b[payload+3] == 0x31) {
                int index = b[payload+4] | (b[payload+5] << 8);
                int count = b[payload+6] | (b[payload+7] << 8);
                if (count <= 0 || index < 0 || index >= count || (expected != 0 && expected != count)) return null;
                expected = count;
                if (chunks == null) chunks = new byte[count][];
                if (chunks.Length != count) return null;
                byte[] data = new byte[payloadLen - 8];
                Buffer.BlockCopy(b, payload + 8, data, 0, data.Length);
                chunks[index] = data;
            }
            p += len;
        }
        if (expected == 0 || chunks == null) return null;
        using (MemoryStream ms = new MemoryStream()) {
            foreach (byte[] part in chunks) {
                if (part == null || part.Length == 0) return null;
                ms.Write(part, 0, part.Length);
            }
            byte[] data = ms.ToArray();
            if (data.Length == 0 || (data.Length & 1) != 0 || data.Length > 65534) return null;
            string path = Encoding.Unicode.GetString(data).TrimEnd('\0');
            return String.IsNullOrWhiteSpace(path) ? null : path;
        }
    }
}
'@

if (-not (Test-Path -LiteralPath $CacheDirectory -PathType Container)) {
    Write-Output 'Cache directory does not exist; nothing to remove.'
    exit 0
}

$removed = 0
$skipped = 0
Get-ChildItem -LiteralPath $CacheDirectory -Force -File -Filter '*.jpg' | ForEach-Object {
    $jpg = $_
    try {
        $source = [VideoCoverCacheIdentity]::ReadSourcePath($jpg.FullName)
        if ([string]::IsNullOrWhiteSpace($source)) { $skipped++; return }
        $expected = [VideoCoverCacheIdentity]::FileNameForVideo($source)
        if (-not [string]::Equals($jpg.Name, $expected, [System.StringComparison]::OrdinalIgnoreCase)) {
            $skipped++
            return
        }
        # Delete only a JPEG whose embedded source path hashes to its filename.
        Remove-Item -LiteralPath $jpg.FullName -Force
        $removed++
    }
    catch {
        Write-Error ("Could not remove verified cache image '{0}': {1}" -f $jpg.Name, $_.Exception.Message)
        exit 2
    }
}
Write-Output ("Removed {0} verified VideoCover JPEG cache file(s). Skipped {1} unverified JPEG file(s)." -f $removed, $skipped)
exit 0
