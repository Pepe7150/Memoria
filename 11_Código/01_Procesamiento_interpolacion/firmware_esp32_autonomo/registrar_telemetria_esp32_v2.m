% =========================================================================
% REGISTRADOR PASIVO DE TELEMETRIA v2 (200 Hz, PARAMETRIZADO EN U [m/s])
% Recibe tramas binarias de 48 bytes desde firmware_esp32_autonomo_v2.ino
% =========================================================================
clc; clear; close all;

puerto_com = "COM3";       % Ajustar al puerto COM del ESP32
baud_rate  = 921600;
T_captura  = 20;           % Duracion de grabacion [s]
fs_telem   = 200;          % 1000 Hz / DIV_TELEMETRIA (5)
N_rec      = T_captura * fs_telem;

TAM_TRAMA  = 48;
HDR_BYTES  = uint8([170, 85]); % 0xAA, 0x55

s = serialport(puerto_com, baud_rate);
cleanupObj = onCleanup(@() clear("s"));

t_rec  = zeros(N_rec, 1);
D_hist = zeros(10, N_rec);
rx_buf = uint8([]);
k = 0; t0_us = uint32(0);

fprintf('Grabando telemetria del ESP32 durante %d s (200 Hz)...\n', T_captura);
flush(s);

while k < N_rec
    n_avail = s.NumBytesAvailable;
    if n_avail == 0, pause(0.001); continue; end

    nuevo = uint8(read(s, n_avail, "uint8"));
    rx_buf = [rx_buf, reshape(nuevo, 1, [])]; %#ok<AGROW>

    while numel(rx_buf) >= TAM_TRAMA
        idx = strfind(rx_buf, HDR_BYTES);
        if isempty(idx), rx_buf = rx_buf(end); break; end
        if idx(1) > 1, rx_buf = rx_buf(idx(1):end); end
        if numel(rx_buf) < TAM_TRAMA, break; end

        n_paq = floor(numel(rx_buf) / TAM_TRAMA);
        pkts  = reshape(rx_buf(1 : n_paq*TAM_TRAMA), TAM_TRAMA, n_paq);
        chk_c = uint16(mod(sum(double(pkts(1:46, :)), 1), 65536));
        chk_r = typecast(reshape(pkts(47:48, :), [], 1), 'uint16')';

        validos = (pkts(1,:)==170) & (pkts(2,:)==85) & (chk_c==chk_r);
        if all(validos)
            t_lote = typecast(reshape(pkts(3:6, :), [], 1), 'uint32');
            d_lote = reshape(typecast(reshape(pkts(7:46, :), [], 1), 'single'), 10, n_paq);
            for j = 1:n_paq
                if k >= N_rec, break; end
                k = k + 1;
                if k == 1, t0_us = t_lote(j); end
                t_rec(k) = double(t_lote(j) - t0_us) * 1e-6;
                D_hist(:, k) = double(d_lote(:, j));
            end
            rx_buf = rx_buf(n_paq*TAM_TRAMA + 1 : end);
            break;
        else
            rx_buf = rx_buf(3:end);
        end
    end
end

% Detectar si hubo disparo de fail-safe codificado en canal 10 (< -99)
idx_fallo = find(D_hist(10, :) <= -99, 1, 'first');
if ~isempty(idx_fallo)
    cod = round(-D_hist(10, idx_fallo) / 100);
    warning('FAIL-SAFE activado en t = %.3f s (Codigo %d).', t_rec(idx_fallo), cod);
end

figure('Name', 'Telemetria Autonoma ESP32', 'Color', 'w', 'Position', [80,80,950,720]);
subplot(3,1,1);
plot(t_rec, D_hist(8,:), 'k--', 'LineWidth', 1.5); hold on;
plot(t_rec, D_hist(1,:), 'b', 'LineWidth', 1.8);
ylabel('\delta [deg]'); grid on;
legend('Consigna \delta_{cmd}', '\theta_C Kalman (ESP32)', 'Location', 'best');
title('Seguimiento Angular de la Aleta');

subplot(3,1,2);
plot(t_rec, D_hist(3,:), 'k--', 'LineWidth', 1.5); hold on;
plot(t_rec, D_hist(4,:), 'b', 'LineWidth', 1.8);
plot(t_rec, D_hist(6,:), 'r', 'LineWidth', 1.4);
ylabel('Torque [Nm]'); grid on;
legend('M_h objetivo LUT', 'T_A Kalman', 'T_{AC} eje Kalman', 'Location', 'best');
title('Emulacion Aerodinamica y Torque Interno Transmitido');

subplot(3,1,3);
yyaxis left;  plot(t_rec, D_hist(9,:), 'LineWidth', 1.5);  ylabel('Velocidad U [m/s]');
yyaxis right; plot(t_rec, max(D_hist(10,:), -15), 'LineWidth', 1.5); ylabel('\alpha [deg]');
xlabel('Tiempo [s]'); grid on;
title('Condicion de Corriente Libre en Vivo (U, \alpha)');

nombre_mat = sprintf('telemetria_esp32_%s.mat', datestr(now, 'yyyymmdd_HHMMSS'));
save(nombre_mat, 't_rec', 'D_hist');
fprintf('Captura finalizada y guardada en %s\n', nombre_mat);
