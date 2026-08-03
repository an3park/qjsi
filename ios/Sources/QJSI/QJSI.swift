import Foundation
import CQJSI

/// Resolves a worker script specifier to classic JavaScript source.
///
/// Call `resolve` or `reject` exactly once. You may call either synchronously
/// or later from any thread (for example after a network fetch).
/// `new Worker(...)` returns immediately; failures are delivered to
/// `Worker.onerror`. The resolver may be invoked from a dedicated worker
/// thread when a worker creates a nested worker.
public typealias QJSIWorkerScriptResolver = @Sendable (
    _ specifier: String,
    _ resolve: @escaping @Sendable (String) -> Void,
    _ reject: @escaping @Sendable (Error) -> Void
) -> Void

public struct QJSIError: Error, CustomStringConvertible {
    public let status: qjsi_status_t
    public let message: String

    public var description: String { message }
}

public struct QJSIWorkerScriptError: Error, CustomStringConvertible {
    public let message: String
    public var description: String { message }

    public init(_ message: String) {
        self.message = message
    }
}

public final class QJSIValue {
    fileprivate var handle: OpaquePointer?
    fileprivate let runtime: QJSIRuntime
    private let owned: Bool

    fileprivate init(
        handle: OpaquePointer,
        runtime: QJSIRuntime,
        owned: Bool = true
    ) {
        self.handle = handle
        self.runtime = runtime
        self.owned = owned
        runtime.track(self)
    }

    deinit {
        if owned, let handle {
            qjsi_value_release(handle)
        }
    }

    fileprivate func invalidate() {
        if owned, let handle {
            qjsi_value_release(handle)
        }
        handle = nil
    }

    public func number() throws -> Double {
        precondition(Thread.isMainThread, "QJSIValue must be used on the main thread")
        guard let handle else { throw runtime.stoppedError() }
        var result = 0.0
        try runtime.check(qjsi_to_number(handle, &result))
        return result
    }

    public func string() throws -> String {
        precondition(Thread.isMainThread, "QJSIValue must be used on the main thread")
        guard let handle else { throw runtime.stoppedError() }
        var pointer: UnsafeMutablePointer<CChar>?
        var length = 0
        try runtime.check(qjsi_to_string(handle, &pointer, &length))
        defer { qjsi_string_free(pointer) }
        guard let pointer else { return "" }
        return String(decoding: UnsafeBufferPointer(
            start: UnsafeRawPointer(pointer).assumingMemoryBound(to: UInt8.self),
            count: length
        ), as: UTF8.self)
    }

    fileprivate func takeForTransfer() -> OpaquePointer? {
        guard owned else {
            return handle.map { qjsi_value_retain($0) }
        }
        let result = handle
        handle = nil
        return result
    }
}

private final class WeakValueBox {
    weak var value: QJSIValue?

    init(_ value: QJSIValue) {
        self.value = value
    }
}

private final class HostFunctionBox {
    unowned let runtime: QJSIRuntime
    let body: ([QJSIValue]) throws -> QJSIValue?

    init(
        runtime: QJSIRuntime,
        body: @escaping ([QJSIValue]) throws -> QJSIValue?
    ) {
        self.runtime = runtime
        self.body = body
    }
}

private let hostFunctionBridge: qjsi_host_function_fn = {
    _, _, count, arguments, context in
    guard let context else { return nil }
    let box = Unmanaged<HostFunctionBox>.fromOpaque(context).takeUnretainedValue()
    var values: [QJSIValue] = []
    values.reserveCapacity(count)
    for index in 0..<count {
        if let handle = arguments?[index] {
            values.append(QJSIValue(
                handle: qjsi_value_retain(handle)!,
                runtime: box.runtime,
                owned: true
            ))
        }
    }
    return try? box.body(values)?.takeForTransfer()
}

private let hostFunctionFinalizer: qjsi_host_object_finalize_fn = { context in
    guard let context else { return }
    Unmanaged<HostFunctionBox>.fromOpaque(context).release()
}

private final class RuntimeBridgeBox {
    weak var runtime: QJSIRuntime?
    let resolver: QJSIWorkerScriptResolver?

    init(resolver: QJSIWorkerScriptResolver?) {
        self.resolver = resolver
    }
}

private let runtimeWakeBridge: qjsi_wake_fn = { _, delayMilliseconds, context in
    guard let context else { return }
    let box = Unmanaged<RuntimeBridgeBox>.fromOpaque(context).takeUnretainedValue()
    box.runtime?.schedulePump(delayMilliseconds: delayMilliseconds)
}

private let workerResolverBridge: qjsi_worker_script_resolver_fn = {
    _, specifier, request, context in
    guard let request else { return }
    guard let specifier, let context else {
        qjsi_worker_script_request_reject(request, "invalid argument")
        return
    }
    let box = Unmanaged<RuntimeBridgeBox>.fromOpaque(context).takeUnretainedValue()
    guard let resolver = box.resolver else {
        qjsi_worker_script_request_reject(
            request,
            "no Worker script resolver is configured"
        )
        return
    }
    let name = String(cString: specifier)
    resolver(name, { source in
        source.withCString { cString in
            qjsi_worker_script_request_resolve(request, cString, 0)
        }
    }, { error in
        String(describing: error).withCString { cString in
            qjsi_worker_script_request_reject(request, cString)
        }
    })
}

public final class QJSIRuntime {
    fileprivate var handle: OpaquePointer?
    private var bridgeContext: UnsafeMutableRawPointer?
    private var scheduledPump: DispatchWorkItem?
    private var scheduledDeadline: UInt64?
    private var values: [WeakValueBox] = []

    /// Creates a JavaScript runtime.
    ///
    /// - Parameter workerScriptResolver: Starts resolving the string passed to
    ///   `new Worker(...)`. Call the provided `resolve` or `reject` callback
    ///   with classic JavaScript source or an error. Workers are unavailable
    ///   when no resolver is provided.
    public init(workerScriptResolver: QJSIWorkerScriptResolver? = nil) throws {
        precondition(Thread.isMainThread, "QJSIRuntime must be created on the main thread")
        let bridge = Unmanaged.passRetained(
            RuntimeBridgeBox(resolver: workerScriptResolver)
        )
        bridgeContext = bridge.toOpaque()
        var config = qjsi_runtime_config_t()
        config.threading_mode = QJSI_THREADING_CURRENT
        config.on_wake = runtimeWakeBridge
        config.resolve_worker_script = workerResolverBridge
        config.user_data = bridgeContext
        var runtime: OpaquePointer?
        let status = qjsi_runtime_create(&config, &runtime)
        guard status == QJSI_OK, let runtime else {
            bridge.release()
            bridgeContext = nil
            throw QJSIError(
                status: status,
                message: String(cString: qjsi_status_string(status))
            )
        }
        handle = runtime
        bridge.takeUnretainedValue().runtime = self
    }

    deinit {
        if Thread.isMainThread {
            close()
        } else {
            let runtime = handle
            let context = bridgeContext
            handle = nil
            bridgeContext = nil
            DispatchQueue.main.async {
                if let runtime {
                    qjsi_runtime_destroy(runtime)
                }
                if let context {
                    Unmanaged<RuntimeBridgeBox>.fromOpaque(context).release()
                }
            }
        }
    }

    public func close() {
        precondition(Thread.isMainThread, "QJSIRuntime must be closed on the main thread")
        scheduledPump?.cancel()
        scheduledPump = nil
        scheduledDeadline = nil
        for box in values {
            box.value?.invalidate()
        }
        values.removeAll()
        if let handle {
            qjsi_runtime_destroy(handle)
            self.handle = nil
        }
        if let bridgeContext {
            Unmanaged<RuntimeBridgeBox>.fromOpaque(bridgeContext).release()
            self.bridgeContext = nil
        }
    }

    public func evaluate(
        _ source: String,
        filename: String = "<swift>"
    ) throws -> QJSIValue {
        precondition(Thread.isMainThread, "QJSIRuntime must be used on the main thread")
        guard let handle else { throw stoppedError() }
        var value: OpaquePointer?
        let status = qjsi_eval(handle, source, filename, &value)
        try check(status)
        guard let value else {
            throw QJSIError(
                status: QJSI_ERROR_OUT_OF_MEMORY,
                message: "QJSI returned no value"
            )
        }
        return QJSIValue(handle: value, runtime: self)
    }

    public func number(_ value: Double) throws -> QJSIValue {
        precondition(Thread.isMainThread, "QJSIRuntime must be used on the main thread")
        guard let handle else { throw stoppedError() }
        var result: OpaquePointer?
        try check(qjsi_new_number(handle, value, &result))
        return QJSIValue(handle: result!, runtime: self)
    }

    public func string(_ value: String) throws -> QJSIValue {
        precondition(Thread.isMainThread, "QJSIRuntime must be used on the main thread")
        guard let handle else { throw stoppedError() }
        var result: OpaquePointer?
        try check(qjsi_new_string(handle, value, &result))
        return QJSIValue(handle: result!, runtime: self)
    }

    public func installFunction(
        _ name: String,
        argumentCount: Int32 = 0,
        body: @escaping ([QJSIValue]) throws -> QJSIValue?
    ) throws {
        precondition(Thread.isMainThread, "QJSIRuntime must be used on the main thread")
        guard let handle else { throw stoppedError() }
        let box = Unmanaged.passRetained(HostFunctionBox(runtime: self, body: body))
        var function: OpaquePointer?
        let status = qjsi_new_host_function(
            handle,
            name,
            argumentCount,
            hostFunctionBridge,
            box.toOpaque(),
            hostFunctionFinalizer,
            &function
        )
        guard status == QJSI_OK, let function else {
            box.release()
            try check(status)
            return
        }
        defer { qjsi_value_release(function) }
        try check(qjsi_set_global(handle, name, function))
    }

    fileprivate func schedulePump(delayMilliseconds: Int64) {
        let clampedMilliseconds = UInt64(
            max(0, min(delayMilliseconds, Int64.max / 1_000_000))
        )
        let delay = clampedMilliseconds * 1_000_000
        let now = DispatchTime.now().uptimeNanoseconds
        let addition = now.addingReportingOverflow(delay)
        let requestedDeadline = addition.overflow ? UInt64.max : addition.partialValue
        DispatchQueue.main.async { [weak self] in
            guard let self, self.handle != nil else { return }
            if let scheduledDeadline = self.scheduledDeadline,
               scheduledDeadline <= requestedDeadline {
                return
            }
            self.scheduledPump?.cancel()
            let work = DispatchWorkItem { [weak self] in
                guard let self, let handle = self.handle else { return }
                self.scheduledPump = nil
                self.scheduledDeadline = nil
                _ = qjsi_runtime_pump(handle)
            }
            self.scheduledPump = work
            self.scheduledDeadline = requestedDeadline
            let current = DispatchTime.now().uptimeNanoseconds
            let remaining = requestedDeadline > current
                ? requestedDeadline - current
                : 0
            DispatchQueue.main.asyncAfter(
                deadline: .now() + .nanoseconds(Int(min(remaining, UInt64(Int.max)))),
                execute: work
            )
        }
    }

    fileprivate func track(_ value: QJSIValue) {
        values.removeAll { $0.value == nil }
        values.append(WeakValueBox(value))
    }

    fileprivate func check(_ status: qjsi_status_t) throws {
        guard status == QJSI_OK else {
            let detail = handle.flatMap(qjsi_last_exception).map(String.init(cString:))
            throw QJSIError(
                status: status,
                message: detail ?? String(cString: qjsi_status_string(status))
            )
        }
    }

    fileprivate func stoppedError() -> QJSIError {
        QJSIError(
            status: QJSI_ERROR_RUNTIME_STOPPED,
            message: "QJSI runtime is closed"
        )
    }
}
