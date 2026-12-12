import { render, screen, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import type { Session } from "@supabase/supabase-js";
import { MemoryRouter } from "react-router";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import Devices from "../../src/pages/Devices";
import { AuthContext } from "../../src/auth/auth-context";

const supabaseMocks = vi.hoisted(() => ({
    from: vi.fn(),
    select: vi.fn(),
    order: vi.fn(),
    insert: vi.fn(),
    update: vi.fn(),
    remove: vi.fn(),
    eq: vi.fn(),
    selectAfterWrite: vi.fn(),
    single: vi.fn(),
}));

vi.mock("../../src/lib/supabase", () => ({
    supabase: { from: supabaseMocks.from },
}));

const radio = {
    id: 7,
    name: "Radio",
    protocol: "radiolib",
    created_at: "2026-01-02T10:00:00Z",
};

describe("Devices", () => {
    afterEach(() => {
        vi.restoreAllMocks();
    });

    beforeEach(() => {
        localStorage.removeItem("rt-radio-language");
        Object.values(supabaseMocks).forEach((mock) => mock.mockReset());

        // The same chainable builder serves reads and writes.
        const query = {
            select: supabaseMocks.select,
            insert: supabaseMocks.insert,
            update: supabaseMocks.update,
            delete: supabaseMocks.remove,
        };
        supabaseMocks.from.mockReturnValue(query);
        supabaseMocks.select.mockReturnValue({ order: supabaseMocks.order });
        supabaseMocks.order.mockResolvedValue({ data: [radio], error: null });
        supabaseMocks.insert.mockReturnValue({
            select: supabaseMocks.selectAfterWrite,
        });
        supabaseMocks.update.mockReturnValue({ eq: supabaseMocks.eq });
        supabaseMocks.remove.mockReturnValue({ eq: supabaseMocks.eq });
        supabaseMocks.eq.mockReturnValue({
            select: supabaseMocks.selectAfterWrite,
        });
        supabaseMocks.selectAfterWrite.mockReturnValue({
            single: supabaseMocks.single,
        });
    });

    function renderDevices() {
        const session = {
            user: { id: "user-1", email: "user@example.com" },
        } as Session;

        return render(
            <AuthContext.Provider
                value={{ session, loading: false, authError: false }}
            >
                <MemoryRouter>
                    <Devices />
                </MemoryRouter>
            </AuthContext.Provider>,
        );
    }

    it("lists the user's devices with their settings", async () => {
        renderDevices();

        expect(
            await screen.findByRole("heading", { name: "Radio" }),
        ).toBeInTheDocument();
        expect(supabaseMocks.from).toHaveBeenCalledWith("devices");
        expect(screen.getByDisplayValue("Radio")).toBeInTheDocument();
        expect(
            screen.getByDisplayValue("RadioLib (RadioLib.h)"),
        ).toBeInTheDocument();
    });

    it("shows an empty state when there are no devices", async () => {
        supabaseMocks.order.mockResolvedValue({ data: [], error: null });
        renderDevices();

        expect(
            await screen.findByText("You haven't added any devices yet."),
        ).toBeInTheDocument();
    });

    it("reports a load failure", async () => {
        vi.spyOn(console, "error").mockImplementation(() => {});
        supabaseMocks.order.mockResolvedValue({
            data: null,
            error: new Error("boom"),
        });
        renderDevices();

        expect(
            await screen.findByText(/We couldn't load your devices\./),
        ).toBeInTheDocument();
    });

    it("adds a device owned by the signed-in user", async () => {
        const user = userEvent.setup();
        supabaseMocks.single.mockResolvedValue({
            data: {
                id: 8,
                name: "Sensor",
                protocol: "radiohead",
                created_at: radio.created_at,
            },
            error: null,
        });
        renderDevices();
        await screen.findByRole("heading", { name: "Radio" });

        const form = screen.getByRole("heading", { name: "Add device" })
            .parentElement as HTMLElement;
        await user.type(within(form).getByLabelText("Device name"), " Sensor ");
        expect(within(form).getByLabelText("Protocol")).toHaveDisplayValue(
            "Mistry (LoRa.h)",
        );
        await user.selectOptions(
            within(form).getByLabelText("Protocol"),
            "RadioHead (RH_RF95.h)",
        );
        await user.click(
            within(form).getByRole("button", { name: "Add device" }),
        );

        expect(supabaseMocks.insert).toHaveBeenCalledWith({
            owner_id: "user-1",
            name: "Sensor",
            protocol: "radiohead",
        });
        expect(await screen.findByText("Device added.")).toBeInTheDocument();
        expect(
            screen.getByRole("heading", { name: "Sensor" }),
        ).toBeInTheDocument();
    });

    it("saves changes to a device's name and protocol", async () => {
        const user = userEvent.setup();
        supabaseMocks.single.mockResolvedValue({
            data: { ...radio, name: "Base radio", protocol: "radiohead" },
            error: null,
        });
        renderDevices();

        const name = await screen.findByDisplayValue("Radio");
        await user.clear(name);
        await user.type(name, "Base radio");
        await user.selectOptions(
            screen.getByDisplayValue("RadioLib (RadioLib.h)"),
            "RadioHead (RH_RF95.h)",
        );
        await user.click(screen.getByRole("button", { name: "Save changes" }));

        expect(supabaseMocks.update).toHaveBeenCalledWith({
            name: "Base radio",
            protocol: "radiohead",
        });
        expect(supabaseMocks.eq).toHaveBeenCalledWith("id", 7);
        expect(await screen.findByText("Changes saved.")).toBeInTheDocument();
        expect(
            screen.getByRole("heading", { name: "Base radio" }),
        ).toBeInTheDocument();
    });

    it("offers exactly the supported protocols", async () => {
        renderDevices();

        const select = await screen.findByDisplayValue("RadioLib (RadioLib.h)");
        expect(
            within(select)
                .getAllByRole("option")
                .map((o) => o.textContent),
        ).toEqual([
            "Mistry (LoRa.h)",
            "RadioHead (RH_RF95.h)",
            "RadioLib (RadioLib.h)",
        ]);
    });

    it("keeps a stored protocol that is no longer in the list", async () => {
        const user = userEvent.setup();
        supabaseMocks.order.mockResolvedValue({
            data: [{ ...radio, protocol: "future" }],
            error: null,
        });
        supabaseMocks.single.mockResolvedValue({
            data: { ...radio, protocol: "future" },
            error: null,
        });
        renderDevices();

        expect(
            await screen.findByDisplayValue("Unknown (future)"),
        ).toBeInTheDocument();
        await user.click(screen.getByRole("button", { name: "Save changes" }));

        expect(supabaseMocks.update).toHaveBeenCalledWith({
            name: "Radio",
            protocol: "future",
        });
    });

    it("shows an error when saving fails", async () => {
        const user = userEvent.setup();
        vi.spyOn(console, "error").mockImplementation(() => {});
        supabaseMocks.single.mockResolvedValue({
            data: null,
            error: new Error("denied"),
        });
        renderDevices();

        await user.click(
            await screen.findByRole("button", { name: "Save changes" }),
        );

        expect(
            await screen.findByText(
                "We couldn't complete that request. Please try again.",
            ),
        ).toBeInTheDocument();
    });

    it("deletes a device after confirmation", async () => {
        const user = userEvent.setup();
        supabaseMocks.selectAfterWrite.mockResolvedValue({
            data: [{ id: 7 }],
            error: null,
        });
        renderDevices();

        await user.click(
            await screen.findByRole("button", { name: "Delete device" }),
        );
        const dialog = screen.getByRole("dialog");
        expect(
            within(dialog).getByText(
                "Are you sure you want to delete Radio? This cannot be undone.",
            ),
        ).toBeInTheDocument();
        await user.click(
            within(dialog).getByRole("button", {
                name: "Yes, delete this device",
            }),
        );

        expect(supabaseMocks.eq).toHaveBeenCalledWith("id", 7);
        expect(
            await screen.findByText("You haven't added any devices yet."),
        ).toBeInTheDocument();
    });

    it("keeps the device when the delete matched no rows", async () => {
        const user = userEvent.setup();
        vi.spyOn(console, "error").mockImplementation(() => {});
        supabaseMocks.selectAfterWrite.mockResolvedValue({
            data: [],
            error: null,
        });
        renderDevices();

        await user.click(
            await screen.findByRole("button", { name: "Delete device" }),
        );
        await user.click(
            within(screen.getByRole("dialog")).getByRole("button", {
                name: "Yes, delete this device",
            }),
        );

        expect(
            await within(screen.getByRole("dialog")).findByRole("alert"),
        ).toBeInTheDocument();
        expect(screen.getByDisplayValue("Radio")).toBeInTheDocument();
    });
});
