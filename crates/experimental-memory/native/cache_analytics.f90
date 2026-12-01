module fox_bc7_residual
    use, intrinsic :: iso_c_binding, only: c_int32_t, c_int64_t
    implicit none
contains
    function reconstruct(count, base, encoded, precision, output) &
            bind(C, name="fox_bc7_residual_fortran") result(status)
        integer(c_int32_t), value :: count
        integer(c_int32_t), intent(in) :: base(*), encoded(*), precision(*)
        integer(c_int32_t), intent(inout) :: output(*)
        integer(c_int32_t) :: status, symbol, residual, shift, endpoint

        integer(c_int64_t) :: i

        status = 1
        if (count < 0) return
        do i = 1, count
            if (precision(i) < 0 .or. precision(i) > 16) return
        end do

        do i = 1, count
            symbol = iand(encoded(i), 255_c_int32_t)
            residual = ishft(symbol, -1)
            if (btest(symbol, 0)) residual = -residual - 1
            shift = 16 - precision(i)
            endpoint = iand(iand(base(i), 65535_c_int32_t), ishft(65535_c_int32_t, shift))
            output(i) = iand(endpoint + residual * ishft(1_c_int32_t, shift), 65535_c_int32_t)
        end do
        status = 0
    end function reconstruct
end module fox_bc7_residual

module fox_cache_analytics
    use, intrinsic :: iso_c_binding, only: c_int32_t, c_int64_t, c_double
    implicit none
contains
    function demand_ema(count, alpha, previous, observed, output) &
            bind(C, name="fox_demand_ema_fortran") result(status)
        integer(c_int32_t), value :: count
        real(c_double), value :: alpha
        real(c_double), intent(in) :: previous(*), observed(*)
        real(c_double), intent(inout) :: output(*)
        integer(c_int32_t) :: status
        integer(c_int64_t) :: i
        real(c_double) :: history_weight

        status = 1
        if (count < 0 .or. .not. (alpha >= 0.0_c_double .and. alpha <= 1.0_c_double)) return
        history_weight = 1.0_c_double - alpha
        do i = 1, count
            output(i) = history_weight * previous(i) + alpha * observed(i)
        end do
        status = 0
    end function demand_ema
end module fox_cache_analytics
