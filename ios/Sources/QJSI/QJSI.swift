import Foundation
import CQJSI

public struct QJSIError: Error, CustomStringConvertible {
    public let status: qjsi_status_t
    public let message: String

    public var description: String { message }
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
    }

    deinit {
        if owned, let handle {
            qjsi_value_release(handle)
        }
    }

    public func number() throws -> Double {
        guard let handle else { throw runtime.stoppedError() }
        var result = 0.0
        try runtime.check(qjsi_to_number(handle, &result))
        return result
    }

    public func string() throws -> String {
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
            values.append(QJSIValue(handle: handle, runtime: box.runtime, owned: false))
        }
    }
    return try? box.body(values)?.takeForTransfer()
}

private let hostFunctionFinalizer: qjsi_host_object_finalize_fn = { context in
    guard let context else { return }
    Unmanaged<HostFunctionBox>.fromOpaque(context).release()
}

public final class QJSIRuntime {
    fileprivate var handle: OpaquePointer?

    public init() throws {
        var runtime: OpaquePointer?
        let status = qjsi_runtime_create(nil, &runtime)
        guard status == QJSI_OK, let runtime else {
            throw QJSIError(
                status: status,
                message: String(cString: qjsi_status_string(status))
            )
        }
        handle = runtime
    }

    deinit {
        close()
    }

    public func close() {
        if let handle {
            qjsi_runtime_destroy(handle)
            self.handle = nil
        }
    }

    public func evaluate(
        _ source: String,
        filename: String = "<swift>"
    ) throws -> QJSIValue {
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
        guard let handle else { throw stoppedError() }
        var result: OpaquePointer?
        try check(qjsi_new_number(handle, value, &result))
        return QJSIValue(handle: result!, runtime: self)
    }

    public func string(_ value: String) throws -> QJSIValue {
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
