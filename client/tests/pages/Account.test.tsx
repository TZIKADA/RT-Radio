import { render, screen } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import type { Session } from "@supabase/supabase-js";
import { MemoryRouter } from "react-router";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import Account from "../../src/pages/Account";
import { AuthContext } from "../../src/auth/auth-context";

const supabaseMocks = vi.hoisted(() => ({
    updateUser: vi.fn(),
    signOut: vi.fn(),
    rpc: vi.fn(),
}));

vi.mock("../../src/lib/supabase", () => ({
    supabase: {
        auth: {
            updateUser: supabaseMocks.updateUser,
            signOut: supabaseMocks.signOut,
        },
        rpc: supabaseMocks.rpc,
    },
}));

describe("Account", () => {
    afterEach(() => {
        vi.restoreAllMocks();
    });

    beforeEach(() => {
        supabaseMocks.updateUser.mockResolvedValue({ error: null });
        supabaseMocks.signOut.mockResolvedValue({ error: null });
        supabaseMocks.rpc.mockResolvedValue({ error: null });
    });

    function renderAccount() {
        const session = {
            user: { email: "old@example.com" },
        } as Session;

        return render(
            <AuthContext.Provider
                value={{ session, loading: false, authError: false }}
            >
                <MemoryRouter>
                    <Account />
                </MemoryRouter>
            </AuthContext.Provider>,
        );
    }

    it("updates the account email and explains the confirmation step", async () => {
        const user = userEvent.setup();
        renderAccount();

        const emailInput = screen.getByLabelText("Email");
        await user.clear(emailInput);
        await user.type(emailInput, "new@example.com");
        await user.click(screen.getByRole("button", { name: "Update email" }));

        expect(supabaseMocks.updateUser).toHaveBeenCalledWith({
            email: "new@example.com",
        });
        expect(
            await screen.findByText(
                "Check your inbox to confirm the email address change.",
            ),
        ).toBeInTheDocument();
    });

    it("does not submit an unchanged email address", async () => {
        const user = userEvent.setup();
        renderAccount();

        await user.click(screen.getByRole("button", { name: "Update email" }));

        expect(supabaseMocks.updateUser).not.toHaveBeenCalled();
        expect(
            await screen.findByText("That is already the email on your account."),
        ).toBeInTheDocument();
    });

    it("validates password confirmation and updates the password", async () => {
        const user = userEvent.setup();
        renderAccount();

        await user.type(screen.getByLabelText("New password"), "newpassword");
        await user.type(
            screen.getByLabelText("Confirm new password"),
            "different",
        );
        await user.click(
            screen.getByRole("button", { name: "Update password" }),
        );

        expect(screen.getByText("Passwords do not match.")).toBeInTheDocument();
        expect(supabaseMocks.updateUser).not.toHaveBeenCalled();

        await user.clear(screen.getByLabelText("Confirm new password"));
        await user.type(
            screen.getByLabelText("Confirm new password"),
            "newpassword",
        );
        await user.click(
            screen.getByRole("button", { name: "Update password" }),
        );

        expect(supabaseMocks.updateUser).toHaveBeenCalledWith({
            password: "newpassword",
        });
        expect(
            await screen.findByText("Your password has been updated."),
        ).toBeInTheDocument();
    });

    it("displays Supabase errors when credential updates fail", async () => {
        const user = userEvent.setup();
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        const updateError = new Error("Email update failed");
        supabaseMocks.updateUser.mockResolvedValue({
            error: updateError,
        });
        renderAccount();

        const emailInput = screen.getByLabelText("Email");
        await user.clear(emailInput);
        await user.type(emailInput, "new@example.com");
        await user.click(screen.getByRole("button", { name: "Update email" }));

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't complete that request. Please try again.",
        );
        expect(
            screen.getByRole("link", { name: "contact the site administrator." }),
        ).toHaveAttribute("href", "/contact");
        expect(await screen.findByRole("alert")).not.toHaveTextContent(
            "Email update failed",
        );
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Updating account email failed",
            updateError,
        );
    });

    it("shows a support link when a password update fails", async () => {
        const user = userEvent.setup();
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        const updateError = new Error("Password update failed");
        supabaseMocks.updateUser.mockResolvedValue({ error: updateError });
        renderAccount();

        await user.type(screen.getByLabelText("New password"), "newpassword");
        await user.type(
            screen.getByLabelText("Confirm new password"),
            "newpassword",
        );
        await user.click(
            screen.getByRole("button", { name: "Update password" }),
        );

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't complete that request. Please try again.",
        );
        expect(
            screen.getByRole("link", { name: "contact the site administrator." }),
        ).toHaveAttribute("href", "/contact");
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Updating account password failed",
            updateError,
        );
    });

    it("deletes the account after confirmation and signs out locally", async () => {
        const user = userEvent.setup();
        renderAccount();

        await user.click(
            screen.getByRole("button", { name: "Delete account" }),
        );
        expect(supabaseMocks.rpc).not.toHaveBeenCalled();

        await user.click(
            await screen.findByRole("button", {
                name: "Yes, delete my account",
            }),
        );

        expect(supabaseMocks.rpc).toHaveBeenCalledWith("delete_own_account");
        await vi.waitFor(() =>
            expect(supabaseMocks.signOut).toHaveBeenCalledWith({
                scope: "local",
            }),
        );
    });

    it("does not delete the account when the dialog is cancelled", async () => {
        const user = userEvent.setup();
        renderAccount();

        await user.click(
            screen.getByRole("button", { name: "Delete account" }),
        );
        await user.click(await screen.findByRole("button", { name: "Cancel" }));

        expect(supabaseMocks.rpc).not.toHaveBeenCalled();
    });

    it("shows a support link when deleting the account fails", async () => {
        const user = userEvent.setup();
        const consoleError = vi
            .spyOn(console, "error")
            .mockImplementation(() => {});
        const deleteError = new Error("Delete failed");
        supabaseMocks.rpc.mockResolvedValue({ error: deleteError });
        renderAccount();

        await user.click(
            screen.getByRole("button", { name: "Delete account" }),
        );
        await user.click(
            await screen.findByRole("button", {
                name: "Yes, delete my account",
            }),
        );

        expect(await screen.findByRole("alert")).toHaveTextContent(
            "We couldn't complete that request. Please try again.",
        );
        expect(supabaseMocks.signOut).not.toHaveBeenCalled();
        expect(consoleError).toHaveBeenCalledWith(
            "[RT-Radio] Deleting account failed",
            deleteError,
        );
    });
});
