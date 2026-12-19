using System.ComponentModel;
using System.Runtime.CompilerServices;
using RoBaStatus.Protocol;

namespace RoBaStatus.Models;

public enum ConnectionTransport
{
    None,
    Usb,
    Bluetooth
}

public sealed class DeviceStatus : INotifyPropertyChanged
{
    private bool _isConnected;
    private ConnectionTransport _transport;
    private byte _highestLayer;
    private uint _activeLayerMask = 1;
    private BatteryReading _rightBattery = BatteryReading.Unknown;
    private BatteryReading _leftBattery = BatteryReading.Unknown;
    private string _message = "roBaを探しています…";
    private DateTimeOffset? _lastUpdated;
    private BuildIdentity _liveBuild = BuildIdentity.Unknown;
    private BuildIdentity _recordedBuild = BuildIdentity.Unknown;

    public BuildIdentity LiveBuild
    {
        get => _liveBuild;
        set => Set(ref _liveBuild, value, false);
    }

    public BuildIdentity RecordedBuild
    {
        get => _recordedBuild;
        set => Set(ref _recordedBuild, value, false);
    }

    public string LiveRightBuild => LiveBuild.Right ?? "未確認";
    public string LiveLeftBuild => LiveBuild.Left ?? "未確認";
    public string RecordedRightBuild => RecordedBuild.Right ?? "記録なし";
    public string RecordedLeftBuild => RecordedBuild.Left ?? "記録なし";

    public event PropertyChangedEventHandler? PropertyChanged;
    public event EventHandler? VisualStateChanged;

    public bool IsConnected
    {
        get => _isConnected;
        set => Set(ref _isConnected, value);
    }

    public ConnectionTransport Transport
    {
        get => _transport;
        set => Set(ref _transport, value);
    }

    public byte HighestLayer
    {
        get => _highestLayer;
        set => Set(ref _highestLayer, value);
    }

    public uint ActiveLayerMask
    {
        get => _activeLayerMask;
        set => Set(ref _activeLayerMask, value);
    }

    public BatteryReading RightBattery
    {
        get => _rightBattery;
        set => Set(ref _rightBattery, value);
    }

    public BatteryReading LeftBattery
    {
        get => _leftBattery;
        set => Set(ref _leftBattery, value);
    }

    public string Message
    {
        get => _message;
        set => Set(ref _message, value, false);
    }

    public DateTimeOffset? LastUpdated
    {
        get => _lastUpdated;
        set => Set(ref _lastUpdated, value, false);
    }

    public string LayerName => LayerCatalog.Name(HighestLayer);
    public string LayerShortName => LayerCatalog.ShortName(HighestLayer);
    public string ActiveLayers => LayerCatalog.ActiveNames(ActiveLayerMask);
    public string ConnectionLabel => !IsConnected
        ? "未接続"
        : Transport switch
        {
            ConnectionTransport.Usb => "USB接続",
            ConnectionTransport.Bluetooth => "Bluetooth接続",
            _ => "接続中"
        };

    public string TransportLabel => Transport switch
    {
        ConnectionTransport.Usb => "USB",
        ConnectionTransport.Bluetooth => "Bluetooth",
        _ => "—"
    };
    public string LastUpdatedLabel => LastUpdated is { } time
        ? $"更新 {time.LocalDateTime:HH:mm:ss}"
        : "未取得";

    private void Set<T>(ref T field, T value, bool affectsVisual = true, [CallerMemberName] string? name = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return;
        }

        field = value;
        OnPropertyChanged(name);

        if (name is nameof(HighestLayer))
        {
            OnPropertyChanged(nameof(LayerName));
            OnPropertyChanged(nameof(LayerShortName));
        }
        else if (name is nameof(ActiveLayerMask))
        {
            OnPropertyChanged(nameof(ActiveLayers));
        }
        else if (name is nameof(IsConnected))
        {
            OnPropertyChanged(nameof(ConnectionLabel));
        }
        else if (name is nameof(Transport))
        {
            OnPropertyChanged(nameof(ConnectionLabel));
            OnPropertyChanged(nameof(TransportLabel));
        }
        else if (name is nameof(LastUpdated))
        {
            OnPropertyChanged(nameof(LastUpdatedLabel));
        }

        if (name is nameof(LiveBuild))
        {
            OnPropertyChanged(nameof(LiveRightBuild));
            OnPropertyChanged(nameof(LiveLeftBuild));
        }
        else if (name is nameof(RecordedBuild))
        {
            OnPropertyChanged(nameof(RecordedRightBuild));
            OnPropertyChanged(nameof(RecordedLeftBuild));
        }

        if (affectsVisual)
        {
            VisualStateChanged?.Invoke(this, EventArgs.Empty);
        }
    }

    private void OnPropertyChanged([CallerMemberName] string? name = null) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
}
