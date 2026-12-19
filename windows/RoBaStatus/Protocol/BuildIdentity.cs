namespace RoBaStatus.Protocol;

public sealed record BuildIdentity(string? Right, string? Left)
{
    public static readonly BuildIdentity Unknown = new(null, null);
}

public static class BuildIdentityParser
{
    public const byte UsbReportId = 2;
    public const int Size = 18;

    public static BuildIdentity Parse(ReadOnlySpan<byte> bytes)
    {
        if (bytes.Length != Size || bytes[0] != 1 || (bytes[1] & ~3) != 0)
        {
            return BuildIdentity.Unknown;
        }

        return new BuildIdentity(
            (bytes[1] & 1) != 0 ? ReadId(bytes.Slice(2, 8)) : null,
            (bytes[1] & 2) != 0 ? ReadId(bytes.Slice(10, 8)) : null);
    }

    public static BuildIdentity ParseUsb(ReadOnlySpan<byte> bytes) =>
        bytes.Length == Size + 1 && bytes[0] == UsbReportId
            ? Parse(bytes[1..])
            : BuildIdentity.Unknown;

    private static string? ReadId(ReadOnlySpan<byte> bytes)
    {
        foreach (var value in bytes)
        {
            if (value != 0)
            {
                return Convert.ToHexString(bytes).ToLowerInvariant();
            }
        }
        return null;
    }
}
