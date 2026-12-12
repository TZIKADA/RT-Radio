import { useEffect, useState, type SubmitEvent } from "react";
import { Alert, Button, Card, Container, Form, Modal } from "react-bootstrap";
import { useAuth } from "../auth/useAuth";
import AppControls from "../components/AppControls";
import AdminErrorAlert from "../components/AdminErrorAlert";
import { useTranslation } from "../components/LanguageProvider";
import { logAppError } from "../lib/errors";
import { supabase } from "../lib/supabase";

const DEVICE_COLUMNS = "id,name,protocol,created_at";

// Mirrors the `radio_protocol` enum of the API. Add new protocols here when
// the enum gains values.
const PROTOCOLS = [
    { value: "mistry", label: "Mistry (LoRa.h)" },
    { value: "radiohead", label: "RadioHead (RH_RF95.h)" },
    { value: "radiolib", label: "RadioLib (RadioLib.h)" },
] as const;
const DEFAULT_PROTOCOL = PROTOCOLS[0].value;

function isKnownProtocol(value: string) {
    return PROTOCOLS.some((option) => option.value === value);
}

type Device = {
    id: number;
    name: string;
    protocol: string;
    createdAt: string;
};

function parseDevice(value: unknown): Device {
    if (
        typeof value !== "object" ||
        value === null ||
        !("id" in value) ||
        typeof value.id !== "number" ||
        !("name" in value) ||
        typeof value.name !== "string" ||
        !("protocol" in value) ||
        typeof value.protocol !== "string" ||
        !("created_at" in value) ||
        typeof value.created_at !== "string"
    ) {
        throw new Error("Device has an invalid format.");
    }

    return {
        id: value.id,
        name: value.name,
        protocol: value.protocol,
        createdAt: value.created_at,
    };
}

type ProtocolSelectProps = {
    value: string;
    onChange: (value: string) => void;
    // The protocol a saved device already has. If the API returns a value this
    // client does not know yet, it stays selectable instead of being lost.
    current?: string;
};

function ProtocolSelect({ value, onChange, current }: ProtocolSelectProps) {
    const { t } = useTranslation();
    const isUnknown = current !== undefined && !isKnownProtocol(current);

    return (
        <Form.Select
            dir="ltr"
            value={value}
            onChange={(event) => onChange(event.target.value)}
            required
        >
            {isUnknown && (
                <option value={current}>
                    {t("unknownProtocol")} ({current})
                </option>
            )}
            {PROTOCOLS.map((option) => (
                <option key={option.value} value={option.value}>
                    {option.label}
                </option>
            ))}
        </Form.Select>
    );
}

function formatDate(date: string, language: string) {
    const parsedDate = new Date(date);
    if (Number.isNaN(parsedDate.getTime())) return null;

    return new Intl.DateTimeFormat(language, { dateStyle: "medium" }).format(
        parsedDate,
    );
}

type DeviceCardProps = {
    device: Device;
    onSaved: (device: Device) => void;
    onDelete: (device: Device) => void;
};

function DeviceCard({ device, onSaved, onDelete }: DeviceCardProps) {
    const { language, t } = useTranslation();
    const [name, setName] = useState(device.name);
    const [protocol, setProtocol] = useState(device.protocol);
    const [busy, setBusy] = useState(false);
    const [error, setError] = useState<string | null>(null);
    const [message, setMessage] = useState<string | null>(null);
    const createdOn = formatDate(device.createdAt, language);

    async function save(event: SubmitEvent<HTMLFormElement>) {
        event.preventDefault();
        setError(null);
        setMessage(null);

        const nextName = name.trim();
        const nextProtocol = protocol;
        if (
            !isKnownProtocol(nextProtocol) &&
            nextProtocol !== device.protocol
        ) {
            setError(t("invalidProtocol"));
            return;
        }

        setBusy(true);
        try {
            // `.single()` fails when row-level security hid the row, so a
            // silently ignored update is reported instead of looking saved.
            const { data, error: updateError } = await supabase
                .from("devices")
                .update({ name: nextName, protocol: nextProtocol })
                .eq("id", device.id)
                .select(DEVICE_COLUMNS)
                .single();
            if (updateError) throw updateError;

            const saved = parseDevice(data);
            setName(saved.name);
            setProtocol(saved.protocol);
            setMessage(t("deviceSaved"));
            onSaved(saved);
        } catch (updateFailure) {
            logAppError("Updating device failed", updateFailure);
            setError(t("requestFailed"));
        } finally {
            setBusy(false);
        }
    }

    return (
        <Card className="shadow-sm mb-3">
            <Card.Body className="p-4">
                <Form onSubmit={save}>
                    <div className="d-flex flex-wrap justify-content-between align-items-baseline gap-2 mb-3">
                        <Card.Title as="h2" className="h5 mb-0 text-break">
                            {device.name}
                        </Card.Title>
                        <small className="text-muted">
                            {t("deviceCode")}:{" "}
                            <code dir="ltr">{device.id}</code>
                            {createdOn && ` · ${t("deviceCreated")} ${createdOn}`}
                        </small>
                    </div>

                    {error && (
                        <Alert variant="danger" role="alert">
                            {error}
                        </Alert>
                    )}
                    {message && (
                        <Alert variant="success" role="status">
                            {message}
                        </Alert>
                    )}

                    <Form.Group
                        className="mb-3"
                        controlId={`device-${device.id}-name`}
                    >
                        <Form.Label>{t("deviceName")}</Form.Label>
                        <Form.Control
                            type="text"
                            dir="auto"
                            value={name}
                            onChange={(event) => setName(event.target.value)}
                            required
                        />
                    </Form.Group>
                    <Form.Group
                        className="mb-4"
                        controlId={`device-${device.id}-protocol`}
                    >
                        <Form.Label>{t("deviceProtocol")}</Form.Label>
                        <ProtocolSelect
                            value={protocol}
                            onChange={setProtocol}
                            current={device.protocol}
                        />
                        <Form.Text muted>{t("deviceProtocolHelp")}</Form.Text>
                    </Form.Group>

                    <div className="d-flex flex-wrap gap-2">
                        <Button type="submit" disabled={busy}>
                            {busy ? t("saving") : t("saveChanges")}
                        </Button>
                        <Button
                            type="button"
                            variant="outline-danger"
                            onClick={() => onDelete(device)}
                            disabled={busy}
                        >
                            {t("deleteDevice")}
                        </Button>
                    </div>
                </Form>
            </Card.Body>
        </Card>
    );
}

export default function Devices() {
    const { session } = useAuth();
    const { t } = useTranslation();
    const [devices, setDevices] = useState<Device[]>([]);
    const [loading, setLoading] = useState(true);
    const [loadError, setLoadError] = useState(false);

    const [newName, setNewName] = useState("");
    const [newProtocol, setNewProtocol] = useState<string>(DEFAULT_PROTOCOL);
    const [addBusy, setAddBusy] = useState(false);
    const [addError, setAddError] = useState<string | null>(null);
    const [addMessage, setAddMessage] = useState<string | null>(null);

    const [pendingDelete, setPendingDelete] = useState<Device | null>(null);
    const [deleteBusy, setDeleteBusy] = useState(false);
    const [deleteError, setDeleteError] = useState<string | null>(null);

    useEffect(() => {
        let active = true;

        async function loadDevices() {
            setLoading(true);
            setLoadError(false);

            try {
                // Row-level security limits this to the signed-in owner.
                const { data, error } = await supabase
                    .from("devices")
                    .select(DEVICE_COLUMNS)
                    .order("id");
                if (error) throw error;

                const loaded = ((data ?? []) as unknown[]).map(parseDevice);
                if (active) setDevices(loaded);
            } catch (loadFailure) {
                logAppError("Loading devices failed", loadFailure);
                if (active) setLoadError(true);
            } finally {
                if (active) setLoading(false);
            }
        }

        void loadDevices();
        return () => {
            active = false;
        };
    }, []);

    async function addDevice(event: SubmitEvent<HTMLFormElement>) {
        event.preventDefault();
        setAddError(null);
        setAddMessage(null);

        const name = newName.trim();
        const protocol = newProtocol;
        if (!isKnownProtocol(protocol)) {
            setAddError(t("invalidProtocol"));
            return;
        }
        if (!session) return;

        setAddBusy(true);
        try {
            const { data, error } = await supabase
                .from("devices")
                .insert({ owner_id: session.user.id, name, protocol })
                .select(DEVICE_COLUMNS)
                .single();
            if (error) throw error;

            const created = parseDevice(data);
            setDevices((current) => [...current, created]);
            setNewName("");
            setNewProtocol(DEFAULT_PROTOCOL);
            setAddMessage(t("deviceAddedMessage"));
        } catch (addFailure) {
            logAppError("Adding device failed", addFailure);
            setAddError(t("requestFailed"));
        } finally {
            setAddBusy(false);
        }
    }

    async function deleteDevice() {
        if (!pendingDelete) return;
        setDeleteError(null);
        setDeleteBusy(true);

        try {
            const { data, error } = await supabase
                .from("devices")
                .delete()
                .eq("id", pendingDelete.id)
                .select("id");
            if (error) throw error;
            if (!data || data.length === 0) {
                throw new Error("Device was not deleted.");
            }

            const removedId = pendingDelete.id;
            setDevices((current) =>
                current.filter((device) => device.id !== removedId),
            );
            setPendingDelete(null);
        } catch (deleteFailure) {
            logAppError("Deleting device failed", deleteFailure);
            setDeleteError(t("requestFailed"));
        } finally {
            setDeleteBusy(false);
        }
    }

    function replaceDevice(saved: Device) {
        setDevices((current) =>
            current.map((device) => (device.id === saved.id ? saved : device)),
        );
    }

    return (
        <Container className="py-5" style={{ maxWidth: "48rem" }}>
            <AppControls />

            <main className="pt-3">
                <h1 className="h2 mb-4">{t("devices")}</h1>

                <Card className="shadow-sm mb-4">
                    <Card.Body className="p-4">
                        <Card.Title as="h2" className="h5 mb-3">
                            {t("addDevice")}
                        </Card.Title>
                        <Form onSubmit={addDevice}>
                            {addError && (
                                <Alert variant="danger" role="alert">
                                    {addError}
                                </Alert>
                            )}
                            {addMessage && (
                                <Alert variant="success" role="status">
                                    {addMessage}
                                </Alert>
                            )}
                            <Form.Group className="mb-3" controlId="new-device-name">
                                <Form.Label>{t("deviceName")}</Form.Label>
                                <Form.Control
                                    type="text"
                                    dir="auto"
                                    value={newName}
                                    onChange={(event) =>
                                        setNewName(event.target.value)
                                    }
                                    required
                                />
                            </Form.Group>
                            <Form.Group
                                className="mb-4"
                                controlId="new-device-protocol"
                            >
                                <Form.Label>{t("deviceProtocol")}</Form.Label>
                                <ProtocolSelect
                                    value={newProtocol}
                                    onChange={setNewProtocol}
                                />
                                <Form.Text muted>
                                    {t("deviceProtocolHelp")}
                                </Form.Text>
                            </Form.Group>
                            <Button type="submit" disabled={addBusy}>
                                {addBusy ? t("saving") : t("addDevice")}
                            </Button>
                        </Form>
                    </Card.Body>
                </Card>

                {loadError && <AdminErrorAlert message={t("devicesLoadFailed")} />}
                {loading && <p className="text-muted">{t("loadingDevices")}</p>}
                {!loading && !loadError && devices.length === 0 && (
                    <p className="text-muted">{t("noDevices")}</p>
                )}
                {!loading &&
                    !loadError &&
                    devices.map((device) => (
                        <DeviceCard
                            key={device.id}
                            device={device}
                            onSaved={replaceDevice}
                            onDelete={(target) => {
                                setDeleteError(null);
                                setPendingDelete(target);
                            }}
                        />
                    ))}
            </main>

            <Modal
                show={pendingDelete !== null}
                onHide={() => !deleteBusy && setPendingDelete(null)}
                centered
            >
                <Modal.Header closeButton={!deleteBusy}>
                    <Modal.Title as="h2" className="h5">
                        {t("deleteDevice")}
                    </Modal.Title>
                </Modal.Header>
                <Modal.Body>
                    {deleteError && <AdminErrorAlert message={deleteError} />}
                    {pendingDelete &&
                        t("deleteDeviceConfirm").replace(
                            "{name}",
                            pendingDelete.name,
                        )}
                </Modal.Body>
                <Modal.Footer>
                    <Button
                        variant="secondary"
                        onClick={() => setPendingDelete(null)}
                        disabled={deleteBusy}
                    >
                        {t("cancel")}
                    </Button>
                    <Button
                        variant="danger"
                        onClick={() => void deleteDevice()}
                        disabled={deleteBusy}
                    >
                        {deleteBusy ? t("deleting") : t("confirmDeleteDevice")}
                    </Button>
                </Modal.Footer>
            </Modal>
        </Container>
    );
}
