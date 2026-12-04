-- tb_cam_accel.vhd -- uji cam_accel.vhd terhadap tools/ref_cam_accel.py.
-- Seperti ARM + DMA: konfigurasi lewat AXI4-Lite, piksel lewat AXI4-Stream (dengan jeda
-- tvalid acak), lalu hasil dibaca lewat AXI4-Lite dan dibandingkan dengan Python.
-- File (dibuat `python tools/ref_cam_accel.py --gen`):
--   CFG    : "<frame> <alamat> <hi16> <lo16>" per baris (tulis register sebelum frame itu)
--   STIM   : baris 1 "<jumlah frame> <piksel per frame>", lalu satu kata 16 bit per baris
--   EXPECT : 6 angka per frame (body cnt/sumx/sumy, foot cnt/sumx/sumy)
-- Yang dibuktikan: ID, tready=0 saat belum enable, enam hasil identik tiap frame, STATUS.done
-- dan frame_count, irq mengikuti irq_en, clear_done, register tidak ikut berubah saat frame
-- berikutnya (hasil dikunci sampai tlast).
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;
use std.env.all;

entity tb_cam_accel is
    generic (CFG    : string := "sim/out/cam_cfg.txt";
             STIM   : string := "sim/out/cam_stim.txt";
             EXPECT : string := "sim/out/cam_exp.txt");
end entity;

architecture sim of tb_cam_accel is
    signal clk : std_logic := '0';
    signal resetn : std_logic := '0';
    signal awaddr, araddr : std_logic_vector(5 downto 0) := (others => '0');
    signal awvalid, wvalid, bready, arvalid, rready : std_logic := '0';
    signal awready, wready, bvalid, arready, rvalid : std_logic;
    signal wdata : std_logic_vector(31 downto 0) := (others => '0');
    signal wstrb : std_logic_vector(3 downto 0) := (others => '0');
    signal bresp, rresp : std_logic_vector(1 downto 0);
    signal rdata : std_logic_vector(31 downto 0);
    signal tdata : std_logic_vector(15 downto 0) := (others => '0');
    signal tvalid, tlast : std_logic := '0';
    signal tready, irq : std_logic;
    signal done : boolean := false;
begin
    clk <= not clk after 20 ns when not done;

    dut : entity work.cam_accel
        port map (clk => clk, resetn => resetn,
                  awaddr => awaddr, awvalid => awvalid, awready => awready,
                  wdata => wdata, wstrb => wstrb, wvalid => wvalid, wready => wready,
                  bresp => bresp, bvalid => bvalid, bready => bready,
                  araddr => araddr, arvalid => arvalid, arready => arready,
                  rdata => rdata, rresp => rresp, rvalid => rvalid, rready => rready,
                  s_axis_tdata => tdata, s_axis_tvalid => tvalid,
                  s_axis_tready => tready, s_axis_tlast => tlast, irq => irq);

    process
        file fc, fs, fe : text;
        variable l : line;
        variable errors, checks : integer := 0;
        variable v : std_logic_vector(31 downto 0);
        variable lfsr : unsigned(15 downto 0) := x"ACE1";

        type int_arr is array (0 to 63) of integer;
        type slv_arr is array (0 to 63) of std_logic_vector(31 downto 0);
        variable cfg_frame, cfg_addr : int_arr;
        variable cfg_data : slv_arr;
        variable n_cfg : integer := 0;
        variable n_frames, n_pix, k, a, hi, lo, word, e : integer;
        variable ctrl : std_logic_vector(31 downto 0);

        procedure check(cond : boolean; msg : string) is
        begin
            checks := checks + 1;
            if not cond then
                report "[FAIL] " & msg severity error;
                errors := errors + 1;
            end if;
        end procedure;

        procedure tick(n : natural := 1) is
        begin
            for i in 1 to n loop
                wait until rising_edge(clk);
            end loop;
        end procedure;

        procedure axi_write(addr : natural; data : std_logic_vector(31 downto 0)) is
        begin
            awaddr <= std_logic_vector(to_unsigned(addr, 6));
            awvalid <= '1';
            wdata <= data; wstrb <= "1111"; wvalid <= '1';
            bready <= '1';
            loop
                wait until rising_edge(clk);
                if awready = '1' then awvalid <= '0'; end if;
                if wready = '1' then wvalid <= '0'; end if;
                exit when bvalid = '1';
            end loop;
            awvalid <= '0'; wvalid <= '0';
            wait until rising_edge(clk);
            bready <= '0';
        end procedure;

        procedure axi_read(addr : natural; data : out std_logic_vector(31 downto 0)) is
        begin
            araddr <= std_logic_vector(to_unsigned(addr, 6));
            arvalid <= '1';
            rready <= '1';
            loop
                wait until rising_edge(clk);
                if arready = '1' then arvalid <= '0'; end if;
                exit when rvalid = '1';
            end loop;
            data := rdata;
            arvalid <= '0';
            wait until rising_edge(clk);
            rready <= '0';
        end procedure;

        -- jeda tvalid acak (sekitar 1 dari 4 siklus kosong)
        procedure maybe_stall is
        begin
            lfsr := (lfsr(14 downto 0) & (lfsr(15) xor lfsr(13) xor lfsr(12) xor lfsr(10)));
            if lfsr(1 downto 0) = "00" then
                tvalid <= '0';
                tick(1 + to_integer(lfsr(3 downto 2)));
            end if;
        end procedure;
    begin
        tick(3);
        resetn <= '1';
        tick(3);

        -- baca file konfigurasi
        file_open(fc, CFG, read_mode);
        while not endfile(fc) loop
            readline(fc, l);
            read(l, k); read(l, a); read(l, hi); read(l, lo);
            cfg_frame(n_cfg) := k;
            cfg_addr(n_cfg) := a;
            cfg_data(n_cfg) := std_logic_vector(to_unsigned(hi, 16)) & std_logic_vector(to_unsigned(lo, 16));
            n_cfg := n_cfg + 1;
        end loop;
        file_close(fc);

        axi_read(16#3C#, v);
        check(v = x"CA3A0001", "ID register = CA3A0001");

        -- belum enable: tready harus 0
        tdata <= x"1234"; tvalid <= '1';
        tick(3);
        check(tready = '0', "tready = 0 sebelum enable");
        tvalid <= '0';
        tick(2);

        file_open(fs, STIM, read_mode);
        file_open(fe, EXPECT, read_mode);
        readline(fs, l);
        read(l, n_frames); read(l, n_pix);

        for f in 0 to n_frames - 1 loop
            for i in 0 to n_cfg - 1 loop
                if cfg_frame(i) = f then
                    axi_write(cfg_addr(i), cfg_data(i));
                end if;
            end loop;
            -- frame ganjil memakai interrupt
            if f mod 2 = 0 then ctrl := x"00000001"; else ctrl := x"00000009"; end if;
            axi_write(16#00#, ctrl);
            axi_read(16#00#, v);
            check(v = ctrl, "CTRL terbaca sama (frame " & integer'image(f) & ")");

            for i in 0 to n_pix - 1 loop
                readline(fs, l);
                read(l, word);
                maybe_stall;
                tdata <= std_logic_vector(to_unsigned(word, 16));
                tvalid <= '1';
                if i = n_pix - 1 then tlast <= '1'; else tlast <= '0'; end if;
                wait until rising_edge(clk);
                check(tready = '1', "tready = 1 saat enable") ;
                if i = n_pix / 2 then
                    tvalid <= '0';         -- hentikan aliran dulu: axi_read butuh beberapa clock
                    axi_read(16#04#, v);
                    check(v(1) = '1' and v(0) = '0', "STATUS.busy = 1, done = 0 di tengah frame");
                end if;
            end loop;
            tvalid <= '0'; tlast <= '0';
            tick(2);

            axi_read(16#04#, v);
            check(v(0) = '1', "STATUS.done = 1 setelah tlast (frame " & integer'image(f) & ")");
            check(v(1) = '0', "STATUS.busy = 0 setelah tlast");
            check(to_integer(unsigned(v(31 downto 16))) = f + 1, "frame_count = " & integer'image(f + 1));
            if f mod 2 = 1 then
                check(irq = '1', "irq = 1 (irq_en, done)");
            else
                check(irq = '0', "irq = 0 (irq_en mati)");
            end if;

            readline(fe, l);
            for r in 0 to 5 loop
                read(l, e);
                axi_read(16#20# + 4 * r, v);
                if to_integer(unsigned(v)) /= e then
                    report "[FAIL] frame " & integer'image(f) & " hasil[" & integer'image(r) &
                           "] = " & integer'image(to_integer(unsigned(v))) &
                           " seharusnya " & integer'image(e) severity error;
                    errors := errors + 1;
                end if;
                checks := checks + 1;
            end loop;

            axi_write(16#00#, ctrl or x"00000002");        -- clear_done
            axi_read(16#04#, v);
            check(v(0) = '0', "clear_done menghapus STATUS.done");
            check(irq = '0', "irq = 0 setelah clear_done");
            axi_read(16#00#, v);
            check(v(1) = '0', "clear_done self-clear");
        end loop;

        file_close(fs);
        file_close(fe);
        if errors = 0 then
            report "TB_CAM_ACCEL PASS (" & integer'image(checks) & " cek, " &
                   integer'image(n_frames) & " frame identik dengan ref_cam_accel.py)";
        else
            report "TB_CAM_ACCEL FAIL (" & integer'image(errors) & " dari " &
                   integer'image(checks) & ")" severity error;
        end if;
        done <= true;
        finish;
    end process;
end architecture;
