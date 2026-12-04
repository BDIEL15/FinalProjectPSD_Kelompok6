-- cam_accel.vhd -- akselerator input kamera: segmentasi dua penanda warna + jumlah/centroid.
--
-- Jalur data: ARM menaruh frame YUYV di DDR -> AXI DMA (MM2S) -> aliran AXI4-Stream 16 bit
-- ke blok ini (satu piksel per clock) -> ARM membaca 6 register hasil lewat AXI4-Lite.
-- Aturan hitung = tools/ref_cam_accel.py (bit-exact) = sw/detector/detector.c (det_find_markers).
--
-- Piksel 16 bit (byte YUYV little-endian): [7:0] = Y, [15:8] = U (piksel genap) atau V (ganjil).
-- Piksel genap menyimpan Y dan U; piksel ganjil melengkapi V, lalu KEDUA piksel pasangan
-- dicek (U/V dipakai bersama), sehingga tidak ada koreksi chroma.
--   cocok(piksel) = di dalam ROI  dan  Y >= y_min  dan  (U-cu)^2 + (V-cv)^2 <= r2
-- Per penanda dikumpulkan: jumlah piksel, jumlah x, jumlah y. Centroid = jumlah / jumlah piksel
-- (dibagi di ARM, 2 pembagian per frame). tlast = piksel terakhir frame: hasil dikunci,
-- STATUS.done = 1 (menetap sampai CTRL.clear_done), frame_count naik.
--
-- Syarat: lebar frame GENAP, jumlah piksel per frame genap (YUYV memang begitu).
-- Kecepatan: 1 piksel/clock. Pada 25 MHz (clock AXI sistem) frame 320x240 = 3,1 ms.
--
-- Register (AXI4-Lite, 32 bit, offset byte):
--   0x00 CTRL    [0] enable (tready = 1 hanya bila enable)  [1] clear_done (tulis 1, self-clear)
--                [3] irq_en
--   0x04 STATUS  RO: [0] done  [1] busy (frame sedang masuk)  [31:16] frame_count
--   0x08 FRAME   [10:0] lebar frame (piksel)
--   0x0C ROI_X   [10:0] x0  [26:16] x1 (eksklusif)
--   0x10 ROI_Y   [10:0] y0  [26:16] y1 (eksklusif)
--   0x14 BODY_UV [7:0] cu  [15:8] cv      0x18 FOOT_UV [7:0] cu  [15:8] cv
--   0x1C MATCH   [17:0] r2 (= radius^2)  [31:24] y_min
--   0x20..0x34   RO: body_count, body_sumx, body_sumy, foot_count, foot_sumx, foot_sumy
--   0x3C ID      RO: 0xCA3A0001
-- irq = done and irq_en.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity cam_accel is
    port (
        clk     : in  std_logic;
        resetn  : in  std_logic;
        -- AXI4-Lite slave
        awaddr  : in  std_logic_vector(5 downto 0);
        awvalid : in  std_logic;
        awready : out std_logic;
        wdata   : in  std_logic_vector(31 downto 0);
        wstrb   : in  std_logic_vector(3 downto 0);
        wvalid  : in  std_logic;
        wready  : out std_logic;
        bresp   : out std_logic_vector(1 downto 0);
        bvalid  : out std_logic;
        bready  : in  std_logic;
        araddr  : in  std_logic_vector(5 downto 0);
        arvalid : in  std_logic;
        arready : out std_logic;
        rdata   : out std_logic_vector(31 downto 0);
        rresp   : out std_logic_vector(1 downto 0);
        rvalid  : out std_logic;
        rready  : in  std_logic;
        -- AXI4-Stream slave (dari AXI DMA, lebar 16 bit)
        s_axis_tdata  : in  std_logic_vector(15 downto 0);
        s_axis_tvalid : in  std_logic;
        s_axis_tready : out std_logic;
        s_axis_tlast  : in  std_logic;
        irq           : out std_logic
    );
end entity;

architecture rtl of cam_accel is
    type cfg_t is array (0 to 7) of std_logic_vector(31 downto 0);
    type res_t is array (0 to 5) of unsigned(31 downto 0);

    -- awal: lebar 320, ROI penuh 320x240, hijau neon (U=54,V=34), magenta (U=202,V=222),
    -- r = 30 (r2 = 900), y_min = 40. Sama dengan detector.c det_params_default.
    constant CFG_RESET : cfg_t := (
        0 => x"00000000",
        1 => x"00000000",                       -- (STATUS: tidak dipakai)
        2 => x"00000140",
        3 => x"01400000",
        4 => x"00F00000",
        5 => x"00002236",
        6 => x"0000DECA",
        7 => x"28000384");
    constant ID_VALUE : std_logic_vector(31 downto 0) := x"CA3A0001";
    constant ZERO_RES : res_t := (others => (others => '0'));

    signal cfg         : cfg_t := CFG_RESET;
    signal clear_pulse : std_logic := '0';

    -- AXI-Lite
    signal aw_ok, w_ok        : std_logic := '0';
    signal aw_addr            : std_logic_vector(5 downto 0) := (others => '0');
    signal w_data             : std_logic_vector(31 downto 0) := (others => '0');
    signal w_strb             : std_logic_vector(3 downto 0) := (others => '0');
    signal bvalid_i, rvalid_i : std_logic := '0';

    -- inti
    signal x, y          : unsigned(10 downto 0) := (others => '0');
    signal y_even, u_reg : unsigned(7 downto 0) := (others => '0');
    signal busy, done_i  : std_logic := '0';
    signal frame_cnt     : unsigned(15 downto 0) := (others => '0');
    signal acc, res      : res_t := ZERO_RES;

    -- (U-cu)^2 + (V-cv)^2, selalu < 2^17
    function dist2(u, v, cu, cv : unsigned(7 downto 0)) return unsigned is
        variable du, dv : signed(9 downto 0);
        variable t      : signed(20 downto 0);
    begin
        du := signed("00" & u) - signed("00" & cu);
        dv := signed("00" & v) - signed("00" & cv);
        t  := resize(du * du, 21) + resize(dv * dv, 21);
        return unsigned(t(19 downto 0));
    end function;
begin
    s_axis_tready <= cfg(0)(0) and resetn;
    irq           <= done_i and cfg(0)(3);

    ---------------------------------------------------------------- inti
    core : process (clk)
        variable a      : res_t;
        variable py, pc : unsigned(7 downto 0);
        variable yy     : unsigned(7 downto 0);
        variable xx     : unsigned(10 downto 0);
        variable x0, x1, y0, y1, wv : unsigned(10 downto 0);
        variable cu_b, cv_b, cu_f, cv_f, ymin : unsigned(7 downto 0);
        variable r2     : unsigned(19 downto 0);
        variable in_roi : boolean;
    begin
        if rising_edge(clk) then
            if resetn = '0' then
                x <= (others => '0');
                y <= (others => '0');
                y_even <= (others => '0');
                u_reg <= (others => '0');
                busy <= '0';
                done_i <= '0';
                frame_cnt <= (others => '0');
                acc <= ZERO_RES;
                res <= ZERO_RES;
            else
                if clear_pulse = '1' then
                    done_i <= '0';
                end if;

                if s_axis_tvalid = '1' and cfg(0)(0) = '1' then
                    busy <= '1';
                    py := unsigned(s_axis_tdata(7 downto 0));
                    pc := unsigned(s_axis_tdata(15 downto 8));
                    wv   := unsigned(cfg(2)(10 downto 0));
                    x0   := unsigned(cfg(3)(10 downto 0));
                    x1   := unsigned(cfg(3)(26 downto 16));
                    y0   := unsigned(cfg(4)(10 downto 0));
                    y1   := unsigned(cfg(4)(26 downto 16));
                    cu_b := unsigned(cfg(5)(7 downto 0));
                    cv_b := unsigned(cfg(5)(15 downto 8));
                    cu_f := unsigned(cfg(6)(7 downto 0));
                    cv_f := unsigned(cfg(6)(15 downto 8));
                    r2   := resize(unsigned(cfg(7)(17 downto 0)), 20);
                    ymin := unsigned(cfg(7)(31 downto 24));

                    a := acc;
                    if x(0) = '0' then
                        -- piksel genap: simpan Y dan U, tunggu V dari piksel ganjil
                        y_even <= py;
                        u_reg  <= pc;
                    else
                        for k in 0 to 1 loop
                            if k = 0 then
                                yy := y_even;
                                xx := x - 1;
                            else
                                yy := py;
                                xx := x;
                            end if;
                            in_roi := (xx >= x0) and (xx < x1) and (y >= y0) and (y < y1);
                            if in_roi and yy >= ymin then
                                if dist2(u_reg, pc, cu_b, cv_b) <= r2 then
                                    a(0) := a(0) + 1;
                                    a(1) := a(1) + resize(xx, 32);
                                    a(2) := a(2) + resize(y, 32);
                                end if;
                                if dist2(u_reg, pc, cu_f, cv_f) <= r2 then
                                    a(3) := a(3) + 1;
                                    a(4) := a(4) + resize(xx, 32);
                                    a(5) := a(5) + resize(y, 32);
                                end if;
                            end if;
                        end loop;
                    end if;

                    if s_axis_tlast = '1' then
                        res <= a;                           -- kunci hasil frame
                        acc <= ZERO_RES;
                        frame_cnt <= frame_cnt + 1;
                        done_i <= '1';                      -- menang atas clear_done
                        busy <= '0';
                        x <= (others => '0');
                        y <= (others => '0');
                    else
                        acc <= a;
                        if x = wv - 1 then
                            x <= (others => '0');
                            y <= y + 1;
                        else
                            x <= x + 1;
                        end if;
                    end if;
                end if;
            end if;
        end if;
    end process;

    ---------------------------------------------------------------- AXI4-Lite
    awready <= '1' when aw_ok = '0' and bvalid_i = '0' and resetn = '1' else '0';
    wready  <= '1' when w_ok = '0' and bvalid_i = '0' and resetn = '1' else '0';
    bresp   <= "00";
    bvalid  <= bvalid_i;
    arready <= '1' when rvalid_i = '0' and resetn = '1' else '0';
    rresp   <= "00";
    rvalid  <= rvalid_i;

    axi : process (clk)
        variable idx : natural range 0 to 15;
        variable aw_now, w_now : std_logic;
        variable a : std_logic_vector(5 downto 0);
        variable d : std_logic_vector(31 downto 0);
        variable s : std_logic_vector(3 downto 0);
        variable merged : std_logic_vector(31 downto 0);
        variable st : std_logic_vector(31 downto 0);
    begin
        if rising_edge(clk) then
            clear_pulse <= '0';
            if resetn = '0' then
                cfg <= CFG_RESET;
                aw_ok <= '0';
                w_ok <= '0';
                bvalid_i <= '0';
                rvalid_i <= '0';
                rdata <= (others => '0');
            else
                -- tangkap alamat dan data tulis (boleh datang terpisah)
                aw_now := aw_ok;
                w_now := w_ok;
                a := aw_addr;
                d := w_data;
                s := w_strb;
                if aw_ok = '0' and bvalid_i = '0' and awvalid = '1' then
                    aw_now := '1';
                    a := awaddr;
                end if;
                if w_ok = '0' and bvalid_i = '0' and wvalid = '1' then
                    w_now := '1';
                    d := wdata;
                    s := wstrb;
                end if;

                if aw_now = '1' and w_now = '1' then
                    idx := to_integer(unsigned(a(5 downto 2)));
                    if idx <= 7 and idx /= 1 then
                        merged := cfg(idx);
                        for b in 0 to 3 loop
                            if s(b) = '1' then
                                merged(8 * b + 7 downto 8 * b) := d(8 * b + 7 downto 8 * b);
                            end if;
                        end loop;
                        if idx = 0 then
                            if s(0) = '1' and d(1) = '1' then
                                clear_pulse <= '1';
                            end if;
                            merged(1) := '0';               -- clear_done self-clear
                        end if;
                        cfg(idx) <= merged;
                    end if;
                    aw_ok <= '0';
                    w_ok <= '0';
                    bvalid_i <= '1';
                else
                    aw_ok <= aw_now;
                    w_ok <= w_now;
                    aw_addr <= a;
                    w_data <= d;
                    w_strb <= s;
                end if;
                if bvalid_i = '1' and bready = '1' then
                    bvalid_i <= '0';
                end if;

                -- baca
                if rvalid_i = '0' and arvalid = '1' then
                    idx := to_integer(unsigned(araddr(5 downto 2)));
                    if idx = 1 then
                        st := (others => '0');
                        st(0) := done_i;
                        st(1) := busy;
                        st(31 downto 16) := std_logic_vector(frame_cnt);
                        rdata <= st;
                    elsif idx <= 7 then
                        rdata <= cfg(idx);
                    elsif idx <= 13 then
                        rdata <= std_logic_vector(res(idx - 8));
                    elsif idx = 15 then
                        rdata <= ID_VALUE;
                    else
                        rdata <= (others => '0');
                    end if;
                    rvalid_i <= '1';
                elsif rvalid_i = '1' and rready = '1' then
                    rvalid_i <= '0';
                end if;
            end if;
        end if;
    end process;
end architecture;
