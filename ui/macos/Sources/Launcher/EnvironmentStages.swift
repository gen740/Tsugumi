import TsugumiRPC
import TsugumiVMTypes

// The Host vocabulary of a starting environment, read back into the VM's
// console stages (the helper writes it: vm/macos/runtime VMHost Stages.swift).

extension Tsugumi_Host_EnvironmentStage {
  /// The environment's step while its shared VM starts.
  public init(vmStage vm: VMStage) {
    switch vm {
    case .image: self = .vmImage
    case .disk: self = .vmDisk
    case .boot: self = .vmBoot
    case .store: self = .vmStore
    case .nix: self = .vmNix
    case .network: self = .vmNetwork
    case .checkingStore: self = .vmCheckingStore
    case .checkingStoreUpgrade: self = .vmCheckingStoreUpgrade
    case .supervisor, .ready: self = .vmSupervisor
    }
  }

  /// How far along a start is at this step: the steps are known, in order.
  public var fraction: Double? {
    self == .unspecified ? nil : Double(rawValue - 1) / Double(Self.max.rawValue)
  }
}

extension VMStage {
  /// The step HostRuntime reports; nil when the VM is not starting.
  public init?(_ stage: Tsugumi_Host_VMStage) {
    switch stage {
    case .image: self = .image
    case .disk: self = .disk
    case .boot: self = .boot
    case .store: self = .store
    case .nix: self = .nix
    case .network: self = .network
    case .checkingStore: self = .checkingStore
    case .checkingStoreUpgrade: self = .checkingStoreUpgrade
    case .supervisor: self = .supervisor
    case .ready: self = .ready
    case .none_: return nil
    }
  }
}
