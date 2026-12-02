-- Lets a signed-in user delete their own account from the client.
-- Run once in the Supabase SQL editor (or add as a migration).
--
-- The client is configured with `db: { schema: "api" }`, so the function lives
-- in the `api` schema. The user_headers rows are removed automatically by the
-- existing ON DELETE CASCADE foreign key on auth.users.

CREATE OR REPLACE FUNCTION "api"."delete_own_account"()
RETURNS void
LANGUAGE plpgsql
SECURITY DEFINER
SET search_path = ''
AS $$
DECLARE
  uid uuid := auth.uid();
BEGIN
  IF uid IS NULL THEN
    RAISE EXCEPTION 'Not authenticated' USING ERRCODE = '28000';
  END IF;

  DELETE FROM auth.users WHERE id = uid;
END;
$$;

REVOKE ALL ON FUNCTION "api"."delete_own_account"() FROM PUBLIC, anon;
GRANT EXECUTE ON FUNCTION "api"."delete_own_account"() TO authenticated;
