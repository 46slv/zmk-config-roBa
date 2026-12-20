using System.IO;
using RoBaStatus.Models;
using RoBaStatus.Protocol;
using RoBaStatus.Services;

namespace RoBaStatus.Tests;

public class BuildIdentityTests
{
    [Fact]
    public void OldUsbAndBleStillParseTheirStatusAndHaveNoLiveBuild()
    {
        byte[] legacy = [1, 0, 0, 1, 0, 0, 0, 75, 60, 0, 43, 0];
        Assert.True(StatusPacketParser.TryParse(legacy, out var ble));
        Assert.Equal<byte?>(60, ble!.LeftBattery);
        Assert.True(StatusPacketParser.TryParseUsbPayload([1, .. legacy], out var usb));
        Assert.Equal<byte?>(75, usb!.RightBattery);
        Assert.Equal(BuildIdentity.Unknown, BuildIdentityParser.Parse(legacy));
        Assert.Equal(BuildIdentity.Unknown, BuildIdentityParser.ParseUsb([1, .. legacy]));
    }

    [Fact]
    public void UsbFeatureAndBleSidecarReturnTheSameIndependentIds()
    {
        byte[] packet = [1, 3, 1, 35, 69, 103, 137, 171, 205, 239,
            254, 220, 186, 152, 118, 84, 50, 16];
        var expected = new BuildIdentity("0123456789abcdef", "fedcba9876543210");
        Assert.Equal(expected, BuildIdentityParser.Parse(packet));
        Assert.Equal(expected, BuildIdentityParser.ParseUsb([2, .. packet]));
        packet[1] = 1;
        Assert.Equal(expected with { Left = null }, BuildIdentityParser.Parse(packet));
        packet[1] = 2;
        Assert.Equal(expected with { Right = null }, BuildIdentityParser.Parse(packet));
        packet[1] = 16;
        Assert.Equal(BuildIdentity.Unknown, BuildIdentityParser.Parse(packet));
        Assert.Equal(BuildIdentity.Unknown, BuildIdentityParser.ParseUsb([2, .. packet[..15]]));
    }

    [Fact]
    public void ManualRecordNeverBecomesLiveAndSurvivesLiveDisconnect()
    {
        string path = Path.Combine(Path.GetTempPath(), Guid.NewGuid().ToString("N") + ".json");
        try
        {
            File.WriteAllText(path, """
                {"schema":"roba-flash-record/v1","R":{
                  "build_id":"0123456789abcdef","git_commit":"0000000000000000000000000000000000000000",
                  "uf2_sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                }}
                """);
            var status = new DeviceStatus { RecordedBuild = FlashRecord.Read(path) };
            Assert.Equal("未確認", status.LiveRightBuild);
            Assert.Equal("記録なし", status.RecordedLeftBuild);
            status.LiveBuild = new BuildIdentity("fedcba9876543210", "1111111111111111");
            Assert.Equal("fedcba9876543210", status.LiveRightBuild);
            Assert.Equal("0123456789abcdef", status.RecordedRightBuild);
            status.LiveBuild = BuildIdentity.Unknown;
            Assert.Equal("未確認", status.LiveLeftBuild);
            Assert.Equal("0123456789abcdef", status.RecordedRightBuild);
        }
        finally
        {
            File.Delete(path);
        }
    }
}
