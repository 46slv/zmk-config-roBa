using System.IO;
using System.Text.Json;
using RoBaStatus.Protocol;

namespace RoBaStatus.Services;

public static class FlashRecord
{
    public static readonly string DefaultPath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "RoBaStatus", "last-flashed.json");

    // These strings are a human record, never an observation from either controller.
    public static BuildIdentity Read(string path)
    {
        try
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read,
                FileShare.ReadWrite | FileShare.Delete);
            if (stream.Length > 16 * 1024)
            {
                return BuildIdentity.Unknown;
            }
            using var document = JsonDocument.Parse(stream);
            var root = document.RootElement;
            if (root.ValueKind != JsonValueKind.Object ||
                !root.TryGetProperty("schema", out var schema) ||
                schema.ValueKind != JsonValueKind.String ||
                schema.GetString() != "roba-flash-record/v1")
            {
                return BuildIdentity.Unknown;
            }

            return new BuildIdentity(ReadSide(root, "R"), ReadSide(root, "L"));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException)
        {
            return BuildIdentity.Unknown;
        }
    }

    private static string? ReadSide(JsonElement root, string side)
    {
        if (!root.TryGetProperty(side, out var value) || value.ValueKind != JsonValueKind.Object)
        {
            return null;
        }

        static string? Field(JsonElement element, string key) =>
            element.TryGetProperty(key, out var val) && val.ValueKind == JsonValueKind.String
                ? val.GetString() : null;

        var id = Field(value, "build_id");
        var commit = Field(value, "git_commit");
        var digest = Field(value, "uf2_sha256");
        return id is { Length: 16 } && id.All(Uri.IsHexDigit) && id.Any(c => c != '0') &&
            commit is { Length: 40 } && commit.All(Uri.IsHexDigit) &&
            digest is { Length: 64 } && digest.All(Uri.IsHexDigit)
                ? id.ToLowerInvariant()
                : null;
    }
}
